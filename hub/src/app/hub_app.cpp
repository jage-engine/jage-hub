#include "app/hub_app.hpp"
#include "app/look.hpp"

#include <algorithm>
#include <memory>
#include <cstdio>
#include <string>
#include <utility>

#include "app/data.hpp"
#include "app/instance.hpp"
#include "commands/run.hpp"
#include "pages/pages.hpp"
#include "public_source.hpp"
#include "self_update.hpp"
#include "settings.hpp"
#include "jage/assets/image.hpp"
#include "jage/core/diagnostics.hpp"
#include "jage/core/json.hpp"
#include "jage/platform/file.hpp"
#include "jage/platform/process.hpp"
#include "jage/platform/time.hpp"
#include "jage/platform/dialog.hpp"
#include "jage/platform/window.hpp"
#include "jage/rhi/rhi.hpp"
#include "jage/ui/style.hpp"

namespace jage::hub {

namespace {

#if defined(__APPLE__)
constexpr bool kMac = true;
#else
constexpr bool kMac = false;
#endif
constexpr std::string_view kMenus[] = {"file", "window", "help"};

// A colour token of the generated tokens.uss, so the clear colour follows the design system.
ui::Color token_color(std::string_view data, std::string_view name, ui::Color fallback) {
    std::string text;
    if (!platform::read_text(platform::join(data, "tokens.uss"), text)) return fallback;
    const std::string key = std::string(name) + ":";
    const std::size_t at = text.find(key);
    if (at == std::string::npos) return fallback;
    const std::size_t start = at + key.size();
    const std::size_t end = text.find(';', start);
    std::string_view value(text);
    value = value.substr(start, end == std::string::npos ? std::string_view::npos : end - start);
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) value.remove_prefix(1);
    while (!value.empty() && (value.back() == ' ' || value.back() == '\t')) value.remove_suffix(1);
    ui::Color c = fallback;
    return ui::parse_color(value, c) ? c : fallback;
}

ui::WindowHostDesc host_desc(const HubApp::Options& o) {
    ui::WindowHostDesc d;
    d.subsystem = "hub";
    d.device_name = "jage-hub";
    d.title = "JAGE Hub";
    d.width = HubApp::kDefaultWidth;
    d.height = HubApp::kDefaultHeight;
    d.stylesheets = {platform::join(o.data, "tokens.uss"), platform::join(o.data, "hub.uss")};
    d.font_directory = platform::join(o.data, "fonts");
    d.installed_font_fallback = false;
    d.clear = token_color(o.data, "--bg-0", d.clear);
    d.headless = o.headless;
    d.file_drops = true;
    return d;
}

std::string keys_text(std::string_view key) {
    ui::Shortcut s;
    s.ctrl = true;
    s.key = std::string(key);
    return ui::shortcut_text(s, kMac);
}

std::string page_neighbour(std::string_view id, ui::NavigationDirection direction) {
    const auto all = pages();
    for (std::size_t i = 0; i < all.size(); ++i) {
        if (all[i].id != id) continue;
        if (direction == ui::NavigationDirection::Up && i > 0) return std::string(all[i - 1].id);
        if (direction == ui::NavigationDirection::Down && i + 1 < all.size()) return std::string(all[i + 1].id);
    }
    return {};
}

}  // namespace

HubApp::HubApp(Options options) : options_(std::move(options)), host_(host_desc(options_)) {
    if (options_.home.empty()) options_.home = engine_home();
    if (options_.identity.version.empty()) options_.identity = compiled_identity(options_.state);
    if (options_.hub_program.empty()) options_.hub_program = console_program();
    if (!options_.now_ns) options_.now_ns = [] { return platform::monotonic_ns(); };
    if (!options_.launch) options_.launch = system_launch();
    if (!options_.free_bytes) options_.free_bytes = [](std::string_view path, std::uint64_t& n) { return platform::free_disk_bytes(path, n); };
    ops_.set_lock_folder(platform::join(options_.home, "locks"));
}

HubApp::~HubApp() {
    // the background work and the operations end after this: the window goes at once, so a quit never shows a window that hangs
    if (!host_.windows().empty() && main_window().window != 0) platform::show_window(main_window().window, false);
    cancel_operations();
    // a read is safe to end, so the quit never waits on one; a removal is waited for
    cancel_feed_reads();
    cancel_platform_reads();
    cancel_new_reads();
}

bool HubApp::init(std::string& error) {
    if (!prepare_data(options_.data, options_.state, error)) return false;
    if (!host_.init(error)) return false;
    const std::string markup_file = platform::join(options_.data, "hub.uxml");
    std::string markup;
    if (!platform::read_text(markup_file, markup)) { error = "cannot read " + markup_file; return false; }
    ui::Document& doc = document();
    if (!doc.load_markup(markup, "hub.uxml") || !doc.issues().empty()) {
        error = markup_file + " does not load";
        if (!doc.issues().empty()) error += ": line " + std::to_string(doc.issues().front().line) + " " + doc.issues().front().message;
        return false;
    }
    ui::WindowHostHooks hooks;
    hooks.shortcut = [this](const ui::Shortcut& pressed) { return run_shortcut(pressed); };
    hooks.event = [this](ui::HostWindow* w, const platform::Event& e) {
        const bool closing = e.type == platform::EventType::Quit || (e.type == platform::EventType::WindowClose && w == &main_window());
        if (!closing || !operation_running()) return false;
        request_quit();
        return true;
    };
    hooks.upload = [this](ui::CanvasRenderer& r, bool offscreen) { thumbnails_->upload(r, offscreen); };
    host_.set_hooks(std::move(hooks));
    attach_icons(doc.root());
    // twice the mark's size in the rail and on the first start's card, so a dense screen draws it sharp
    Thumbnail mark, large;
    if (!load_mark(64, mark, error) || !load_mark(144, large, error)) return false;
    thumbnails_->set("jage-mark", std::move(mark));
    thumbnails_->set("jage-mark-large", std::move(large));
    host_.painter().set_image_provider(thumbnails_);
    wire();
    wire_packages();
    wire_update();
    wire_start();
    wire_platforms();
    wire_new_project();
    refresh_projects();
    refresh_about();
    // before the Hub itself is installed nothing is written into the home
    if (std::string why; !install_page() && !keep_public_source(options_.state, options_.home, why))
        core::emit(core::Severity::Warning, "hub", "the public source is not among the feeds: " + why);
    if (install_page()) build_install_page();
    last_poll_ns_ = platform::monotonic_ns();
    return true;
}

void HubApp::wire() {
    ui::Document& doc = document();
    for (const Page& p : pages()) {
        const std::string id(p.id);
        if (ui::Element* rail = doc.find("rail-" + id)) {
            rail->on_click = [this, id](ui::Element&) { show_page(id); };
            rail->on_navigation = [this, id](ui::Element&, ui::NavigationEvent& e) {
                if (e.kind != ui::NavigationEvent::Kind::Move) return;
                const std::string next = page_neighbour(id, e.direction);
                if (next.empty()) return;
                show_page(next);
                if (ui::Element* to = document().find("rail-" + next)) document().focus(to);
                e.prevented = e.stopped = true;
            };
        }
        if (ui::Element* item = doc.find("menu-item-page-" + id)) item->on_click = [this, id](ui::Element&) { close_menu(); show_page(id); };
    }
    for (const std::string_view m : kMenus) {
        const std::string id(m);
        if (ui::Element* button = doc.find("menu-" + id)) button->on_click = [this, id](ui::Element&) { if (menu_ == id) close_menu(); else open_menu(id); };
    }
    if (ui::Element* e = doc.find("menu-item-new-project")) e->on_click = [this](ui::Element&) { close_menu(); show_page("new-project"); };
    if (ui::Element* e = doc.find("menu-item-open-project")) e->on_click = [this](ui::Element&) { open_folder(); };
    if (ui::Element* e = doc.find("menu-keys-open-project")) e->set_text(keys_text("o"));
    if (ui::Element* e = doc.find("new-search")) e->on_text_changed = [this](ui::Element& field) { template_search_ = std::string(field.text()); new_.rebuild = true; };
    if (ui::Element* e = doc.find("learn-search")) e->on_text_changed = [this](ui::Element& field) { learn_search_ = std::string(field.text()); learn_dirty_ = true; };
    for (const char* id : {"rail-logs", "about-open-logs"})
        if (ui::Element* e = doc.find(id)) e->on_click = [this](ui::Element&) { show_folder(std::string(platform::parent_path(options_.identity.hub_log)), page_ == "about" ? "about-logs-line" : "projects-line"); };
    if (ui::Element* e = doc.find("projects-open")) e->on_click = [this](ui::Element&) { open_folder(); };
    if (ui::Element* e = doc.find("projects-new")) e->on_click = [this](ui::Element&) { show_page("new-project"); };
    if (ui::Element* e = doc.find("projects-search")) e->on_text_changed = [this](ui::Element& field) { search_ = field.text(); search_dirty_ = true; };
    if (ui::Element* e = doc.find("dialog-cancel")) e->on_click = [this](ui::Element&) { close_dialog(); };
    for (const char* action : {"packages", "show", "remove"})
        if (ui::Element* e = doc.find("menu-item-row-" + std::string(action))) e->on_click = [this, action](ui::Element&) { run_row_action(action); };
    if (ui::Element* e = doc.find("dialog-install")) {
        e->on_click = [this](ui::Element&) {
            const std::string folder = dialog_folder_, commit = dialog_commit_, feed = dialog_feed_;
            close_dialog();
            start_install(folder, commit, feed);
        };
    }
    if (ui::Element* e = doc.find("engines-check")) e->on_click = [this](ui::Element&) { check_feeds(); };
    if (ui::Element* e = doc.find("engines-install-file")) e->on_click = [this](ui::Element&) { install_engine_file(); };
    if (ui::Element* e = doc.find("engines-update")) {
        e->on_click = [this](ui::Element&) {
            if (!available_.has_update) return;
            const std::string name = engine_name(available_.update);
            start_operation("Update to engine " + name, {"engine", "update"}, "engine", [this, name](const platform::OperationState& st) {
                engine_done(st, "The update to engine " + name);
                if (st.stage == platform::OperationState::Stage::Succeeded) set_line("engines-status", update_text(st.result), false);
            }, "engines-status");
        };
    }
    if (ui::Element* e = doc.find("engines-check-feeds")) {
        e->set_checked(hub::check_feeds(read_settings(options_.state)));
        e->on_change = [this](ui::Element& t) {
            if (!write_setting(options_.state, "check_feeds", core::json::Value(t.checked()))) set_line("engines-status", "The setting could not be written: hub.log says why.", true);
        };
    }
    if (ui::Element* e = doc.find("feeds-add")) e->on_click = [this](ui::Element&) { show_feed_dialog(); };
    if (ui::Element* e = doc.find("box-cancel")) e->on_click = [this](ui::Element&) { close_box(); };
    if (ui::Element* e = doc.find("box-other")) {
        e->on_click = [this](ui::Element&) {
            std::function<void()> other = box_other_;
            close_box();
            if (other) other();
        };
    }
    if (ui::Element* e = doc.find("install-start")) e->on_click = [this](ui::Element&) { start_install(); };
    if (ui::Element* e = doc.find("install-quit")) e->on_click = [this](ui::Element&) { if (!installing_) host_.request_quit(); };
    if (ui::Element* e = doc.find("about-uninstall")) e->on_click = [this](ui::Element&) { ask_uninstall(); };
    if (ui::Element* e = doc.find("about-menu-change")) e->on_click = [this](ui::Element&) { change_menu_entry(); };
    wire_paths();
    if (ui::Element* e = doc.find("box-ok")) {
        e->on_click = [this](ui::Element&) {
            std::function<void()> ok = box_ok_;
            close_box();
            if (ok) ok();
        };
    }
    if (ui::Element* e = doc.find("feed-cancel")) e->on_click = [this](ui::Element&) { close_feed_dialog(); };
    if (ui::Element* e = doc.find("feed-access")) {
        e->on_click = [this](ui::Element&) {
            platform::FileDialogDesc desc;
            desc.title = "Choose an access file";
            ask_path(desc, false, [this](const std::string& file) {
                const ui::Element* field = document().find("feed-name");
                const std::string name = field != nullptr ? std::string(field->text()) : std::string();
                set_line("feed-line", "Reading " + clean_line(file, 400) + " ...", false);
                auto result = std::make_shared<std::pair<bool, std::string>>();
                background_.run([result, home = options_.home, file, name] {
                    FeedRow row;
                    result->first = add_feed_from_access(home, file, name, row, result->second);
                    if (result->first) result->second = "Added the source " + row.name + " (" + row.location + "). JAGE Hub keeps its own copy of the access file.";
                }, [this, result] { feed_added(result->first, result->second); });
            });
        };
    }
    if (ui::Element* e = doc.find("feed-folder")) {
        e->on_click = [this](ui::Element&) {
            platform::FileDialogDesc desc;
            desc.title = "Choose a source folder";
            ask_path(desc, true, [this](const std::string& folder) {
                if (ui::Element* f = document().find("feed-location")) f->set_text(folder);
                main_window().dirty = true;
            });
        };
    }
    if (ui::Element* e = doc.find("feed-token")) {
        e->on_click = [this](ui::Element&) {
            platform::FileDialogDesc desc;
            desc.title = "Choose the source's token file";
            ask_path(desc, false, [this](const std::string& file) {
                feed_token_file_ = file;
                if (ui::Element* t = document().find("feed-token-text")) t->set_text(clean_line(feed_token_file_, 400));
                main_window().dirty = true;
            });
        };
    }
    if (ui::Element* e = doc.find("feed-add")) {
        e->on_click = [this](ui::Element&) {
            const auto field = [this](const char* id) {
                const ui::Element* f = document().find(id);
                return f != nullptr ? std::string(f->text()) : std::string();
            };
            const std::string name = field("feed-name"), location = field("feed-location"), pin = field("feed-pin");
            if (name.empty() || location.empty()) {
                set_line("feed-line", "A source by hand needs a name and a location: a folder or an https URL.", true);
                return;
            }
            set_line("feed-line", "Adding the source " + clean_line(name, 80) + " ...", false);
            auto result = std::make_shared<std::pair<bool, std::string>>();
            background_.run([result, home = options_.home, name, location, token = feed_token_file_, pin] {
                FeedRow row;
                result->first = add_feed(home, name, location, token, pin, row, result->second);
                if (result->first) result->second = "Added the source " + row.name + " (" + row.location + ").";
            }, [this, result] { feed_added(result->first, result->second); });
        };
    }
    if (ui::Element* e = doc.find("quit-keep")) e->on_click = [this](ui::Element&) { show_quit_dialog(false); };
    if (ui::Element* e = doc.find("quit-cancel")) {
        e->on_click = [this](ui::Element&) {
            show_quit_dialog(false);
            cancel_operations();
            host_.request_quit();
        };
    }
    if (ui::Element* e = doc.find("menu-item-quit")) e->on_click = [this](ui::Element&) { close_menu(); request_quit(); };
    if (ui::Element* e = doc.find("menu-item-about")) e->on_click = [this](ui::Element&) { close_menu(); show_page("about"); };
    if (ui::Element* e = doc.find("menu-item-manual")) {
        e->on_click = [this](ui::Element&) {
            close_menu();
            open_index_when_read_ = true;
            show_page("learn");
        };
    }
    if (ui::Element* e = doc.find("learn-engine")) {
        e->on_change = [this](ui::Element& dropdown) {
            if (dropdown.selected_index() < engines_.size()) set_learn_engine(engines_[dropdown.selected_index()].commit);
        };
    }
    if (ui::Element* e = doc.find("menu-keys-new-project")) e->set_text(keys_text("n"));
    if (ui::Element* e = doc.find("menu-keys-quit")) e->set_text(keys_text("q"));
    if (ui::Element* e = doc.find("menu-scrim")) e->on_click = [this](ui::Element&) { close_menu(); };
    if (ui::Element* root = doc.find("hub")) {
        root->on_navigation = [this](ui::Element&, ui::NavigationEvent& e) {
            if (e.kind != ui::NavigationEvent::Kind::Cancel) return;
            if (!menu_.empty()) close_menu();
            else if (quit_asked_) show_quit_dialog(false);
            else if (path_open_) close_path_dialog();
            else if (box_open_) close_box();
            else if (feed_dialog_open_) close_feed_dialog();
            else if (platforms_.licence_open) close_licence_dialog();
            else if (!dialog_commit_.empty()) close_dialog();
            else return;
            e.prevented = e.stopped = true;
        };
    }
}

void HubApp::show_page(std::string_view id) {
    if (find_page(id) == nullptr || uninstalled_) return;
    if (!dialog_commit_.empty()) close_dialog();
    if (path_open_) close_path_dialog();
    if (box_open_) close_box();
    if (feed_dialog_open_) close_feed_dialog();
    if (platforms_.licence_open) close_licence_dialog();
    // the page's reads end when it is left, so they start nothing in another page's time; it reads again when shown
    if (page_ == "new-project" && id != "new-project") cancel_new_reads();
    // the card of a finished first start is read once
    if (id != "engines") start_.ready = false;
    page_ = std::string(id);
    ui::Document& doc = document();
    for (const Page& p : pages()) {
        const bool on = p.id == id;
        if (ui::Element* e = doc.find("page-" + std::string(p.id))) e->toggle_class("current", on);
        if (ui::Element* e = doc.find("rail-" + std::string(p.id))) e->toggle_class("selected", on);
    }
    main_window().dirty = true;
    if (id == "projects" || id == "engines") rows_dirty_ = true;
    if (id == "engines") {
        engines_dirty_ = true;
        read_feeds_on_open();
    }
    if (id == "packages") packages_.dirty = true;
    if (id == "platforms") platforms_.dirty = true;
    if (id == "new-project") new_.dirty = true;
    if (id == "learn") {
        // a read that failed is tried again whenever the page is shown
        if (!manual_.ok) manual_ = Manual{};
        learn_dirty_ = true;
    }
    // the status bar shows what the first start's card does not
    build_status();
    if (options_.person) (void)write_setting(options_.state, "last_page", core::json::Value(page_));
}

void HubApp::open_menu(std::string_view id) {
    close_menu();
    ui::Document& doc = document();
    ui::Element* popup = doc.find("menu-popup-" + std::string(id));
    ui::Element* button = doc.find("menu-" + std::string(id));
    if (popup == nullptr || button == nullptr) return;
    menu_ = std::string(id);
    button->add_class("open");
    popup->remove_class("hidden");
    if (ui::Element* scrim = doc.find("menu-scrim")) scrim->remove_class("hidden");
    place_menu();
    main_window().dirty = true;
}

void HubApp::place_menu() {
    ui::Document& doc = document();
    (void)doc.update();
    ui::Element* popup = doc.find("menu-popup-" + menu_);
    ui::Element* button = doc.find("menu-" + menu_);
    if (popup == nullptr || button == nullptr) return;
    const ui::Rect r = button->box().world;
    popup->set_inline_property("left", std::to_string(r.x));
    popup->set_inline_property("top", std::to_string(r.y + r.height));
}

void HubApp::close_menu() {
    if (menu_.empty()) return;
    ui::Document& doc = document();
    if (ui::Element* popup = doc.find("menu-popup-" + menu_)) popup->add_class("hidden");
    if (ui::Element* button = doc.find("menu-" + menu_)) button->remove_class("open");
    if (ui::Element* scrim = doc.find("menu-scrim")) scrim->add_class("hidden");
    menu_.clear();
    main_window().dirty = true;
}

bool HubApp::run_shortcut(const ui::Shortcut& pressed) {
    if (pressed.key == "escape" && !pressed.ctrl && !pressed.alt && !pressed.shift && !menu_.empty()) { close_menu(); return true; }
    if (pressed.key == "escape" && !pressed.ctrl && !pressed.alt && !pressed.shift && quit_asked_) { show_quit_dialog(false); return true; }
    if (pressed.key == "escape" && !pressed.ctrl && !pressed.alt && !pressed.shift && path_open_) { close_path_dialog(); return true; }
    if (pressed.key == "escape" && !pressed.ctrl && !pressed.alt && !pressed.shift && box_open_) { close_box(); return true; }
    if (pressed.key == "escape" && !pressed.ctrl && !pressed.alt && !pressed.shift && feed_dialog_open_) { close_feed_dialog(); return true; }
    if (pressed.key == "escape" && !pressed.ctrl && !pressed.alt && !pressed.shift && platforms_.licence_open) { close_licence_dialog(); return true; }
    if (pressed.key == "escape" && !pressed.ctrl && !pressed.alt && !pressed.shift && !dialog_commit_.empty()) { close_dialog(); return true; }
    if (!pressed.ctrl || pressed.alt || pressed.shift) return false;
    if (pressed.key == "n") { close_menu(); show_page("new-project"); return true; }
    if (pressed.key == "q") { close_menu(); request_quit(); return true; }
    if (pressed.key == "o") { open_folder(); return true; }
    if (pressed.key == "f") {
        ui::Document& doc = document();
        ui::Element* page = doc.find("page-" + page_);
        if (page == nullptr) return false;
        std::vector<ui::Element*> found;
        page->query(".hub-search-field", found);
        const auto shown = std::find_if(found.begin(), found.end(), [](const ui::Element* e) {
            for (const ui::Element* up = e; up != nullptr; up = up->parent())
                if (up->has_class("hidden")) return false;
            return true;
        });
        if (shown == found.end()) return false;
        doc.focus(*shown);
        main_window().dirty = true;
        return true;
    }
    return false;
}

void HubApp::poll_requests() {
    last_poll_ns_ = platform::monotonic_ns();
    for (const OpenRequest& r : take_requests(options_.state)) {
        if (!r.page.empty()) {
            if (find_page(r.page) != nullptr) show_page(r.page);
            else core::emit(core::Severity::Info, "hub", "open: this JAGE Hub has no page " + r.page + ", the window stays on " + page_);
        }
        if (!r.engine.empty()) {
            set_learn_engine(r.engine);
            set_platforms_engine(r.engine);
            set_new_engine(r.engine);
        }
        if (!r.project.empty()) {
            refresh_projects();
            if (!select_project(r.project)) core::emit(core::Severity::Info, "hub", "open: " + r.project + " is not in the project list");
        }
        if (r.add_feed) ask_for_feed();
        if (r.uninstall) ask_uninstall();
        ++focus_requests_;
        if (main_window().window != 0) platform::focus_window(main_window().window);
    }
}

void HubApp::focus_when_shown(std::string_view name) {
    focus_name_ = name;
    main_window().dirty = true;
}

bool HubApp::frame(float dt) {
    if (options_.person && platform::monotonic_ns() - last_poll_ns_ >= 1'000'000'000) {
        poll_requests();
        watch_projects_file();
        // the Hub's own update is checked again once a day by the wall clock, which runs on while a Mac sleeps
        if (hub_checked_ns_ != 0 && platform::wall_ns() - hub_checked_ns_ >= std::int64_t{24} * 3600 * 1'000'000'000) check_hub_update();
    }
    (void)background_.poll();
    sync_placeholders();
    if (ops_.poll()) watch_operations();
    else if (status_pending_ && platform::monotonic_ns() - status_drawn_ns_ >= 100'000'000) build_status();
    if (engines_dirty_ && !engines_loading_) refresh_engines();
    if (rows_dirty_) {
        rows_dirty_ = search_dirty_ = false;
        refresh_projects();
    }
    if (search_dirty_) {
        search_dirty_ = false;
        build_project_rows();
    }
    if (packages_.dirty && page_ == "packages") refresh_packages();
    if (packages_.rebuild) build_packages();
    if (platforms_.dirty && page_ == "platforms") refresh_platforms();
    if (platforms_.rebuild) build_platforms();
    // the pictures follow the window to a screen of another scale
    if (page_ == "new-project" && new_.picture_scale > 0 && new_.picture_scale != (main_window().dpi > 0 ? main_window().dpi : 1.0f)) new_.rebuild = true;
    if (new_.dirty && page_ == "new-project") refresh_new_project();
    if (page_ == "new-project") poll_new_check();
    if (new_.rebuild && page_ == "new-project") build_new_project();
    if (learn_dirty_) {
        learn_dirty_ = false;
        refresh_learn();
    }
    sync_start();
    keep_minimum_size();
    bool alive = host_.frame(dt) && !restart_requested_;
    // grids take their column widths from the laid-out page, so a change is drawn in the same frame
    if (alive && fit_grids()) alive = host_.frame(0.0f) && !restart_requested_;
    if (alive && !focus_name_.empty()) {
        if (ui::Element* e = document().find(std::exchange(focus_name_, {}))) document().focus(e);
        alive = host_.frame(0.0f) && !restart_requested_;
    }
    if (!first_paint_logged_ && !options_.headless && host_.repaints() > 0) {
        first_paint_logged_ = true;
        char seconds[32];
        std::snprintf(seconds, sizeof seconds, "%.3f", static_cast<double>(platform::monotonic_ns() - platform::process_start_ns()) / 1e9);
        core::emit(core::Severity::Info, "hub", std::string("start: hub-window ") + seconds + " s");
        if (options_.installed_at_ns > 0) {
            std::snprintf(seconds, sizeof seconds, "%.3f", static_cast<double>(platform::wall_ns() - options_.installed_at_ns) / 1e9);
            core::emit(core::Severity::Info, "hub", std::string("start: hub-install ") + seconds + " s");
        }
    }
    return alive;
}

double HubApp::idle_wait() const {
    double wait = host_.idle_wait(1.0);
    // a status row that moved within the throttle is drawn when it passed
    if (status_pending_ && wait > 0) wait = std::clamp(0.1 - static_cast<double>(platform::monotonic_ns() - status_drawn_ns_) / 1e9, 0.0, wait);
    if (start_.pending && wait > 0) wait = std::clamp(0.1 - static_cast<double>(platform::monotonic_ns() - start_.drawn_ns) / 1e9, 0.0, wait);
    // the New project page wakes for its check 300 ms after the last key, and for "checking" 2 s into a check
    if (const double next = new_project_wait(); next >= 0 && wait > 0) wait = std::min(wait, next);
    if (!options_.person || wait <= 0) return wait;
    const double since = static_cast<double>(platform::monotonic_ns() - last_poll_ns_) / 1e9;
    return std::clamp(1.0 - since, 0.0, wait);
}

bool HubApp::screenshot(std::vector<std::uint8_t>& out, std::string& error) {
    ui::HostWindow& w = main_window();
    return host_.screenshot(w, out, error);
}

void report_start_error(std::string_view error, bool person) {
    core::emit(core::Severity::Error, "hub", error);
    if (!person) return;
    // a session without a display (a service, an ssh login on Windows) would wait on a box nobody sees
    if (platform::dialog_answers_pending() > 0 || platform::init()) (void)platform::fatal_message_box("JAGE Hub", error);
}

bool reads_feeds_unasked(const WindowRun& run) noexcept { return run.person && !run.headless && run.frames <= 0 && run.screenshot.empty(); }

namespace {
// The setup program's data, unpacked from its verified archive for the window's life.
struct SetupData {
    std::string folder;
    ~SetupData() { if (!folder.empty()) (void)platform::remove_directory(folder); }
};
}  // namespace

int run_window(std::string_view state, const WindowRun& run, bool json) {
    std::string data = find_data_directory();
    SetupData setup;
    if (data.empty() && own_install_source().kind == InstallKind::Resource) {
        std::vector<std::uint8_t> archive;
        std::string error;
        setup.folder = platform::join(platform::temp_directory(), "jage-hub-data-" + std::to_string(platform::current_process_id()));
        if (!setup_archive(archive) || !unpack_setup_data(archive, setup.folder, data, error)) {
            if (run.instance != nullptr) run.instance->release();
            report_start_error("JAGE Hub's setup program cannot read its own data: " + error, run.person);
            return 1;
        }
    }
    if (data.empty()) {
        if (run.instance != nullptr) run.instance->release();
        report_start_error("JAGE Hub's data folder share/jage-hub is not beside " + platform::executable_path(), run.person);
        return 1;
    }
    HubApp::Options options{std::string(state), data, run.headless, run.person, {}, {}, {}, reads_feeds_unasked(run)};
    options.way = run.way;
    options.install = run.install;
    options.installed_at_ns = run.installed_at_ns;
#if defined(__linux__)
    options.menu_entry = true;
    if (run.person && !run.headless) follow_menu_entry(options.home.empty() ? engine_home() : options.home, options.roots, platform::executable_path());
#endif
    options.release_instance = [instance = run.instance] { if (instance != nullptr) instance->release(); };
    HubApp app(std::move(options));
    std::string error;
    if (!app.init(error)) {
        if (run.instance != nullptr) run.instance->release();
        report_start_error(error, run.person);
        return 1;
    }
    if (run.scale > 0) app.set_dpi(run.scale);
    if (run.person) app.open_on_display(run.width, run.height);
    else app.set_size(run.width, run.height);
    std::string page = run.page, project = run.project, engine = run.engine, last_seen;
    bool start_uninstall = run.uninstall, start_add_feed = run.add_feed;
    if (run.person) {
        OpenRequest fresh;
        if (take_start_request(state, platform::wall_ns(), fresh) && page.empty()) {
            page = fresh.page;
            start_uninstall = start_uninstall || fresh.uninstall;
            start_add_feed = start_add_feed || fresh.add_feed;
            if (project.empty()) project = fresh.project;
            if (engine.empty()) engine = fresh.engine;
        }
        last_seen = last_page(read_settings(state));
    }
    page = app.install_page() ? std::string("engines") : app.start_page(page, last_seen);
    if (start_add_feed) page = "engines";
    if (start_uninstall) page = "about";
    if (!engine.empty()) {
        app.set_learn_engine(engine);
        app.set_platforms_engine(engine);
        app.set_new_engine(engine);
    }
    if (find_page(page) == nullptr) page = std::string(default_page());
    if (!app.install_page()) app.show_page(page);
    if (start_add_feed) app.ask_for_feed();
    if (start_uninstall) app.ask_uninstall();
    if (!app.install_page()) app.check_feeds_at_start();
    if (!run.notice.empty()) app.show_update_notice(run.notice, true);
    if (run.after_update.empty() && !app.install_page()) app.check_hub_update_at_start();
    if (!project.empty()) {
        app.refresh_projects();
        if (!app.select_project(project)) core::emit(core::Severity::Info, "hub", "open: " + project + " is not in the project list");
    }
    const int frames = run.frames > 0 ? run.frames : 0;
    const bool interactive = frames == 0;
    double last = static_cast<double>(platform::monotonic_ns()) / 1e9;
    int done = 0;
    const bool watched = !run.after_update.empty();
    const std::string& token = watched ? run.after_update : run.open_switch;
    bool confirmed = token.empty();
    while (true) {
        if (interactive) if (const double wait = app.idle_wait(); wait > 0) platform::wait_events(wait);
        const double now = static_cast<double>(platform::monotonic_ns()) / 1e9;
        const float dt = static_cast<float>(std::min(1.0, now - last));
        last = now;
        if (!app.frame(dt)) break;
        ++done;
        if (!confirmed && (app.host().repaints() > 0 || run.headless)) {
            // a new version takes over after its first paint and its own check; else the old one's watch switches back
            confirmed = true;
            std::vector<std::string> removed;
            const std::string version(hub_version());
            if (!self_check(engine_home(), error) || !confirm_update(engine_home(), token, version, removed, error)) {
                // a switch whose watch is gone has nobody to go back: this window stays
                if (!watched) { core::emit(core::Severity::Warning, "hub", "update: JAGE Hub " + version + " did not confirm its switch: " + error); continue; }
                if (run.instance != nullptr) run.instance->release();
                report_start_error("JAGE Hub " + version + " does not take over: " + error, run.person);
                return 1;
            }
            core::emit(core::Severity::Info, "hub", "update: JAGE Hub " + version + " confirmed" + (removed.empty() ? std::string() : ", removed " + std::to_string(removed.size()) + " older version(s)"));
        }
        if (frames > 0 && done >= frames) break;
    }
    if (run.instance != nullptr) run.instance->release();
    if (run.restart_for_update != nullptr) *run.restart_for_update = app.restart_requested();
    if (!run.screenshot.empty()) {
        std::vector<std::uint8_t> pixels;
        if (!app.screenshot(pixels, error)) {
            std::printf("screenshot: %s\n", error.c_str());
            return 1;
        }
        assets::Image img;
        img.width = app.main_window().width;
        img.height = app.main_window().height;
        img.pixels = std::move(pixels);
        if (!platform::write_file(run.screenshot, assets::encode_png(img))) {
            std::printf("cannot write %s\n", run.screenshot.c_str());
            return 1;
        }
        if (json) {
            core::json::Object o;
            o.emplace_back("screenshot", core::json::Value(run.screenshot));
            o.emplace_back("page", core::json::Value(app.install_page() ? std::string("install") : app.page()));
            if (!app.selected_project().empty()) o.emplace_back("project", core::json::Value(app.selected_project()));
            o.emplace_back("width", core::json::Value(static_cast<std::int64_t>(img.width)));
            o.emplace_back("height", core::json::Value(static_cast<std::int64_t>(img.height)));
            std::printf("%s", core::json::write(core::json::Value(std::move(o))).c_str());
        } else {
            std::printf("wrote %s\n", run.screenshot.c_str());
        }
    }
    return 0;
}

void HubApp::sync_placeholders() {
    ui::Document& doc = document();
    bool changed = false;
    for (const char* field : {"projects-search", "new-search", "new-name", "new-location", "packages-search", "learn-search"}) changed = sync_placeholder(doc, field) || changed;
    // a card of rows without a row draws no empty frame
    for (const char* rows : {"engines-installed", "engines-available", "engines-feeds", "packages-rows", "packages-available"}) {
        ui::Element* e = doc.find(rows);
        if (e == nullptr || e->has_class("hidden") == e->children().empty()) continue;
        e->toggle_class("hidden", e->children().empty());
        changed = true;
    }
    // the status band stands only while an operation or an update has something to say
    if (ui::Element* band = doc.find("status")) {
        const bool empty = std::all_of(band->children().begin(), band->children().end(), [](const ui::ElementPtr& c) { return c->has_class("hidden"); });
        if (band->has_class("hidden") != empty) {
            band->toggle_class("hidden", empty);
            changed = true;
        }
    }
    if (changed) main_window().dirty = true;
}

void HubApp::set_size(std::uint32_t width, std::uint32_t height) { host_.set_size(std::max(width, kMinimumWidth), std::max(height, kMinimumHeight)); }

WindowPlace place_window(const platform::DisplayInfo& display, std::uint32_t width, std::uint32_t height, bool pixels) {
    constexpr float kBorders = 16, kTitleAndBorder = 40;  // around a Windows window's content, in points
    const float unit = pixels && display.scale > 0 ? display.scale : 1.0f;
    const auto fit = [&](std::uint32_t wanted, std::uint32_t area, float frame, std::uint32_t smallest) {
        return std::max(smallest, static_cast<std::uint32_t>(std::clamp(static_cast<float>(area) / unit - frame, 0.0f, static_cast<float>(wanted))));
    };
    WindowPlace p;
    p.width = fit(width, display.width, kBorders, HubApp::kMinimumWidth);
    p.height = fit(height, display.height, kTitleAndBorder, HubApp::kMinimumHeight);
    p.x = display.x + static_cast<std::int32_t>(std::max(0.0f, (static_cast<float>(display.width) - (static_cast<float>(p.width) + kBorders) * unit) / 2));
    p.y = display.y + static_cast<std::int32_t>(std::max(0.0f, (static_cast<float>(display.height) - (static_cast<float>(p.height) + kTitleAndBorder) * unit) / 2));
    return p;
}

void HubApp::open_on_display(std::uint32_t width, std::uint32_t height) {
    const std::vector<platform::DisplayInfo> displays = platform::displays();
    if (main_window().window == 0 || displays.empty()) { set_size(width, height); return; }
    const WindowPlace p = place_window(displays.front(), std::max(width, kMinimumWidth), std::max(height, kMinimumHeight), !kMac);
    set_size(p.width, p.height);
    platform::set_window_position(main_window().window, p.x, p.y);
}

void HubApp::keep_minimum_size() {
    const ui::HostWindow& w = main_window();
    const std::uint32_t pw = w.points_width(), ph = w.points_height();
    if (pw == 0 || ph == 0 || (pw >= kMinimumWidth && ph >= kMinimumHeight)) return;
    host_.set_size(std::max(pw, kMinimumWidth), std::max(ph, kMinimumHeight));
}

bool HubApp::fit_grids() {
    bool changed = false;
    ui::Document& doc = document();
    const std::pair<const char*, float> grids[] = {{"new-templates", kTemplateMinWidth}, {"learn-guides", kGuideMinWidth}, {"learn-topics", kTopicMinWidth}};
    for (const auto& [name, min_width] : grids) {
        ui::Element* grid = doc.find(name);
        if (grid == nullptr || grid->has_class("hidden") || grid->box().world.width <= 0) continue;
        if (fit_grid(*grid, min_width, kGridGap)) {
            changed = true;
            if (std::string_view(name) == "new-templates") new_.rebuild = true;
        }
    }
    if (changed) main_window().dirty = true;
    return changed;
}

}  // namespace jage::hub
