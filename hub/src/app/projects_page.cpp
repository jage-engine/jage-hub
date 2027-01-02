// The Projects page of the window: the rows, their actions, the dialog of an engine that is not installed.
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <memory>
#include <string>
#include <utility>

#include "app/elements.hpp"
#include "app/hub_app.hpp"
#include "app/look.hpp"
#include "commands/run.hpp"
#include "packages.hpp"
#include "state.hpp"
#include "jage/core/diagnostics.hpp"
#include "jage/platform/dialog.hpp"
#include "jage/platform/file.hpp"
#include "jage/platform/process.hpp"
#include "jage/platform/time.hpp"
#include "jage/ui/document.hpp"

namespace jage::hub {

namespace {

constexpr std::int64_t kStatusThrottleNs = 100'000'000;

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

// The console's refusal names a feed, the window says source.
std::string source_words(std::string text) {
    for (const auto& [from, to] : {std::pair<std::string_view, std::string_view>{"configured feed", "source"}, {"a feed gave", "a source gave"}})
        for (std::size_t at = text.find(from); at != std::string::npos; at = text.find(from, at + to.size())) text.replace(at, from.size(), to);
    return text;
}

}  // namespace

std::string HubApp::start_page(std::string_view requested, std::string_view last) const {
    if (!requested.empty()) return std::string(requested);
    if (engines_.empty()) return "engines";
    return std::string(last);
}

std::string operation_text(const platform::OperationState& s) {
    std::string text = clean_line(s.title, 200);
    if (s.group == "package") {
        // the engine counts feeds and packages there, never bytes; a fetch names the git URL as written
        if (!s.step.empty()) text += ": " + (s.step.starts_with("fetch ") ? "fetch " + git_host(std::string_view(s.step).substr(6)) : clean_line(s.step, 200));
        if (s.total > 0) text += ", " + std::to_string(s.done) + " of " + std::to_string(s.total);
        return text;
    }
    // the console's steps name a feed, the window says source
    std::string step = clean_line(s.step, 200);
    if (step == "read feeds" || step.starts_with("read feed ")) step.replace(5, 4, "source");
    if (!step.empty()) text += ": " + step;
    if (s.total > 0) text += ", " + progress_text(static_cast<std::int64_t>(s.done), static_cast<std::int64_t>(s.total));
    else if (s.done > 0) text += ", " + size_text(static_cast<std::int64_t>(s.done));
    return text;
}

void HubApp::set_line(std::string_view element, std::string_view text, bool error) {
    ui::Element* e = document().find(element);
    if (e == nullptr) return;
    e->set_text(clean_line(text, 2000));
    e->toggle_class("hidden", text.empty());
    e->toggle_class("hub-line-error", error);
    main_window().dirty = true;
}

void HubApp::refresh_projects() {
    engines_ = installed_engines(options_.home);
    std::string text;
    (void)platform::read_text(projects_path(options_.state), text);
    projects_text_ = std::move(text);
    projects_ = read_projects(options_.state);
    const auto words = [this]() -> std::string_view {
        std::vector<FeedRow> feeds;
        std::string error;
        if (!engines_.empty()) return {};
        if (configured_feeds(options_.home, feeds, error) && !feeds.empty()) return "No engine is installed: press Install beside one of the versions below.";
        return "No engine is installed. Add a source or an access file, then install one.";
    };
    set_line("engines-line", words(), false);
    build_project_rows();
}

void HubApp::watch_projects_file() {
    std::string text;
    (void)platform::read_text(projects_path(options_.state), text);
    if (text != projects_text_) refresh_projects();
}

void HubApp::build_project_rows() {
    ui::Document& doc = document();
    ui::Element* view = doc.find("projects-list");
    if (view == nullptr) return;
    ui::Element* list = &scroll_content(*view);
    const bool had_focus = doc.focused() != nullptr && doc.focused()->name().starts_with("project-");
    list->clear_children();
    row_folders_.clear();
    const std::string needle = lower(search_);
    for (const ProjectEntry& p : projects_) {
        if (!needle.empty() && lower(p.name).find(needle) == std::string::npos && lower(p.folder).find(needle) == std::string::npos) continue;
        const std::size_t i = row_folders_.size();
        row_folders_.push_back(p.folder);
        const std::string n = std::to_string(i);
        const bool missing = !platform::is_directory(p.folder);
        const InstalledEngineRef* engine = find_engine(engines_, p.commit, p.engine);
        ui::Element& row = add_child(*list, "VisualElement", "project-row-" + n, missing ? "hub-project-row missing" : "hub-project-row", {});
        ui::Element& main = add_child(row, "Button", "project-" + n, p.folder == selected_ ? "hub-project-main selected" : "hub-project-main", {});
        constexpr int kTones[] = {0, 3, 2, 1, 4, 5, 6, 7};
        add_icon(add_child(main, "VisualElement", "project-tile-" + n, "hub-project-tile tone-" + std::to_string(kTones[i % 8]), {}), {}, "project", "hub-icon hub-tile-glyph");
        ui::Element& text = add_child(main, "VisualElement", {}, "hub-project-text", {});
        add_child(text, "Label", "project-name-" + n, "hub-project-name", clean_line(p.name.empty() ? std::string(platform::file_name(p.folder)) : p.name, 200));
        add_child(text, "Label", "project-folder-" + n, "hub-project-folder", clean_line(p.folder, 2000));
        std::string badge = p.commit.empty() ? (p.engine.empty() ? std::string("No engine recorded") : p.engine) : engine_choice_text(p.engine, p.commit, engine != nullptr ? engine->modules : std::string());
        const bool named = !(p.commit.empty() && p.engine.empty());
        if (named && engine == nullptr) badge += ", not installed";
        ui::Element& meta = add_child(row, "VisualElement", {}, "hub-project-meta", {});
        add_badge(meta, "project-engine-" + n, !named ? "" : engine == nullptr ? "warn" : "ok", badge);
        add_child(meta, "Label", "project-opened-" + n, "hub-project-cell", missing ? std::string("Folder missing") : opened_text(p.opened, platform::wall_ns() / 1'000'000'000));
        const std::string folder = p.folder;
        if (missing) {
            main.set_enabled(false);
            add_child(row, "Button", "project-remove-" + n, "hub-button", "Remove from list").on_click = [this, folder](ui::Element&) { remove_project(folder); };
            continue;
        }
        main.on_click = [this, folder](ui::Element&) { selected_ = folder; open_project_row(folder, {}); };
        main.on_focus = [this, folder](ui::Element&) { selected_ = folder; };
        main.on_navigation = [this, i](ui::Element&, ui::NavigationEvent& e) {
            if (e.kind != ui::NavigationEvent::Kind::Move) return;
            const bool up = e.direction == ui::NavigationDirection::Up, down = e.direction == ui::NavigationDirection::Down;
            if (!up && !down) return;
            for (std::size_t j = i; up ? j > 0 : j + 1 < row_folders_.size();) {
                j = up ? j - 1 : j + 1;
                ui::Element* next = document().find("project-" + std::to_string(j));
                if (next == nullptr || !next->enabled()) continue;
                document().focus(next);
                selected_ = row_folders_[j];
                break;
            }
            main_window().dirty = true;
            e.prevented = e.stopped = true;
        };
        add_child(row, "Button", "project-open-" + n, "hub-button", "Open in Editor").on_click = [this, folder](ui::Element&) {
            selected_ = folder;
            open_project_row(folder, {});
        };
        ui::Element& with = add_child(row, "Button", "project-open-with-" + n, "hub-button", "Open with");
        with.on_click = [this, i](ui::Element&) { open_with_menu(i); };
        with.set_enabled(!engines_.empty());
        add_child(row, "Button", "project-more-" + n, "hub-button", "...").on_click = [this, i](ui::Element&) { open_row_menu(i); };
    }
    if (ui::Element* head = doc.find("projects-head")) head->toggle_class("hidden", projects_.empty());
    if (ui::Element* count = doc.find("projects-count")) count->set_text("Recent projects (" + std::to_string(projects_.size()) + ")");
    if (projects_.empty()) set_line("projects-line", engines_.empty() ? "No engine is installed: the Engines page installs one." : "No project yet: New project makes one from a template, Open adds a folder.", false);
    else if (row_folders_.empty()) set_line("projects-line", "No project matches " + search_ + ".", false);
    else if (ui::Element* line = doc.find("projects-line"); line != nullptr && !line->has_class("hub-line-error")) set_line("projects-line", "", false);
    if (had_focus && !selected_.empty()) (void)select_project(selected_);
    main_window().dirty = true;
}

bool HubApp::select_project(std::string_view folder) {
    const std::string key = project_key(folder);
    for (std::size_t i = 0; i < row_folders_.size(); ++i) {
        if (row_folders_[i] != key) continue;
        selected_ = key;
        ui::Document& doc = document();
        for (std::size_t j = 0; j < row_folders_.size(); ++j)
            if (ui::Element* e = doc.find("project-" + std::to_string(j))) e->toggle_class("selected", j == i);
        if (ui::Element* e = doc.find("project-" + std::to_string(i)); e != nullptr && e->enabled()) doc.focus(e);
        main_window().dirty = true;
        return true;
    }
    return false;
}

void HubApp::open_project_row(const std::string& folder, const std::string& engine) {
    close_menu();
    // one editor per project from this window: a second open waits for the first, and a running editor is the one to use
    if (std::find(opening_.begin(), opening_.end(), folder) != opening_.end()) return;
    if (const std::uint32_t pid = running_editor(folder); pid != 0) {
        set_line("projects-line", "The editor of " + folder + " runs already (process " + std::to_string(pid) +
                                      "): switch to its window, JAGE Hub cannot bring another program's window forward.", false);
        return;
    }
    opening_.push_back(folder);
    set_line("projects-line", "Opening " + folder + " ...", false);
    auto result = std::make_shared<OpenResult>();
    background_.run([result, state = options_.state, home = options_.home, folder, engine] { *result = open_project(state, home, folder, engine); },
                    [this, result, folder] {
                        std::erase(opening_, folder);
                        opened(*result);
                    });
}

std::uint32_t HubApp::running_editor(std::string_view folder) const {
    for (const Editor& e : editors_)
        if (e.folder == folder && platform::process_alive(e.pid)) return e.pid;
    return 0;
}

void HubApp::open_folder() {
    close_menu();
    platform::FileDialogDesc desc;
    desc.title = "Open a JAGE project folder";
    ask_path(desc, true, [this](const std::string& folder) { open_chosen_folder(folder); });
}

void HubApp::open_chosen_folder(const std::string& folder) {
    const std::string key = project_key(folder);
    if (std::find(opening_.begin(), opening_.end(), key) != opening_.end()) return;
    if (const std::uint32_t pid = running_editor(key); pid != 0) {
        set_line("projects-line", "The editor of " + key + " runs already (process " + std::to_string(pid) + "): switch to its window, JAGE Hub cannot bring another program's window forward.", false);
        (void)select_project(key);
        return;
    }
    opening_.push_back(key);
    set_line("projects-line", "Adding " + folder + " ...", false);
    auto result = std::make_shared<OpenResult>();
    background_.run(
        [result, state = options_.state, home = options_.home, folder] {
            *result = add_project(state, home, folder, {}, false);
            if (result->ok) *result = open_project(state, home, folder, {});
        },
        [this, result, folder, key] {
            std::erase(opening_, key);
            opened(*result);
            (void)select_project(folder);
        });
}

void HubApp::opened(const OpenResult& r) {
    refresh_projects();
    if (r.ok) {
        std::erase_if(editors_, [&](const Editor& e) { return e.folder == r.project; });
        editors_.push_back(Editor{r.project, r.commit, r.pid});
        selected_ = r.project;
        set_line("projects-line", "Opened " + r.name + " in the editor of engine " + engine_name(r.version, r.commit, modules_of(engines_, r.commit)) + (r.named.empty() ? "." : ", though its project.json names engine " + r.named + "."), false);
        return;
    }
    if (r.engine_missing) {
        if (r.from_file) {
            install_named_engine(r);
            return;
        }
        set_line("projects-line", "", false);
        show_engine_dialog(r);
        return;
    }
    set_line("projects-line", r.refusal, true);
}

void HubApp::install_named_engine(const OpenResult& r) {
    const std::string needs = r.name + " needs engine " + engine_name(r.version, r.commit);
    set_line("projects-line", needs + ": looking for it ...", false);
    opening_.push_back(r.project);
    auto offer = std::make_shared<EngineOffer>();
    background_.run([offer, home = options_.home, commit = r.commit, version = r.version] { *offer = engine_offer(home, commit, version); },
                    [this, offer, r, needs] {
                        std::erase(opening_, r.project);
                        if (!offer->feed.empty()) {
                            start_install(r.project, offer->commit, offer->feed);
                            return;
                        }
                        set_line("projects-line", needs + ": " + source_words(offer->refusal) + ".", true);
                        show_engine_dialog(r);
                    });
}

void HubApp::open_with_menu(std::size_t row) {
    if (row >= row_folders_.size()) return;
    close_menu();
    ui::Element* popup = document().find("menu-popup-open-with");
    if (popup == nullptr) return;
    popup->clear_children();
    const std::string folder = row_folders_[row];
    for (const InstalledEngineRef& e : engines_) {
        ui::Element& item = add_child(*popup, "Button", "open-with-" + e.commit, "hub-menu-item", {});
        add_child(item, "Label", "open-with-text-" + e.commit, "hub-menu-item-title", "JAGE " + engine_text(e) + (e.current ? ", current" : ""));
        item.on_click = [this, folder, commit = e.commit](ui::Element&) { open_project_row(folder, commit); };
    }
    show_row_popup("open-with", "project-open-with-" + std::to_string(row));
}

void HubApp::open_row_menu(std::size_t row) {
    if (row >= row_folders_.size()) return;
    close_menu();
    row_menu_folder_ = row_folders_[row];
    show_row_popup("row", "project-more-" + std::to_string(row));
}

void HubApp::show_row_popup(std::string_view id, std::string_view button_name) {
    ui::Document& doc = document();
    ui::Element* popup = doc.find("menu-popup-" + std::string(id));
    ui::Element* button = doc.find(button_name);
    if (popup == nullptr || button == nullptr) return;
    menu_ = std::string(id);
    popup->remove_class("hidden");
    if (ui::Element* scrim = doc.find("menu-scrim")) scrim->remove_class("hidden");
    (void)doc.update();
    const ui::Rect r = button->box().world;
    const ui::Rect page = doc.find("pages") != nullptr ? doc.find("pages")->box().world : r;
    // the popup ends at the button's right edge where it would leave the page
    const float left = std::min(r.x, std::max(page.x, r.x + r.width - popup->box().world.width));
    popup->set_inline_property("left", std::to_string(left));
    popup->set_inline_property("top", std::to_string(r.y + r.height));
    main_window().dirty = true;
}

void HubApp::run_row_action(std::string_view action) {
    const std::string folder = row_menu_folder_;
    close_menu();
    if (folder.empty()) return;
    if (action == "packages") {
        packages_project_ = folder;
        show_page("packages");
    } else if (action == "show") {
        show_folder(folder);
    } else if (action == "remove") {
        remove_project(folder);
    }
}

void HubApp::show_engine_dialog(const OpenResult& r) {
    ui::Document& doc = document();
    dialog_folder_ = r.project;
    dialog_commit_ = r.commit;
    dialog_feed_.clear();
    // a project that names its engine is offered an engine of its own range only
    const InstalledEngineRef* current = r.from_file ? find_engine(engines_, r.compatible) : current_engine(engines_);
    if (ui::Element* e = doc.find("dialog-text"))
        e->set_text((r.name.empty() ? std::string("This project") : r.name) + " belongs to engine " + engine_name(r.version, r.commit) + ", which is not installed." +
                    (current != nullptr ? " Installed is JAGE " + engine_text(*current) + "." : std::string()));
    if (ui::Element* e = doc.find("dialog-open-current")) {
        e->toggle_class("hidden", current == nullptr);
        if (current != nullptr) {
            // the text above names the modules; a button has no room for them
            e->set_text("Open with " + (current->modules.empty() ? engine_name(current->version, current->commit) : current->version + module_words(current->commit)));
            e->on_click = [this, folder = r.project, commit = current->commit](ui::Element&) {
                close_dialog();
                open_project_row(folder, commit);
            };
        }
    }
    if (ui::Element* e = doc.find("dialog-install")) e->add_class("hidden");
    if (ui::Element* e = doc.find("dialog-scrim")) e->remove_class("hidden");
    focus_when_shown("dialog-cancel");
    // the feeds were just read for an engine the project file names
    if (r.from_file) return;
    // whether a feed offers the engine reads the feeds, which may answer slowly
    auto offer = std::make_shared<EngineOffer>();
    background_.run([offer, home = options_.home, commit = r.commit] { *offer = engine_offer(home, commit); },
                    [this, offer, commit = r.commit] {
                        if (offer->feed.empty() || dialog_commit_ != commit) return;
                        dialog_feed_ = offer->feed;
                        ui::Element* e = document().find("dialog-install");
                        if (e == nullptr) return;
                        e->set_text("Install " + offer->version + module_words(offer->commit));
                        e->remove_class("hidden");
                        main_window().dirty = true;
                    });
}

void HubApp::start_install(const std::string& folder, const std::string& commit, const std::string& feed) {
    const auto done = [this, folder, commit](const platform::OperationState& st) {
        if (st.stage == platform::OperationState::Stage::Cancelled) {
            set_line("projects-line", "The install of engine " + engine_name({}, commit) + " was cancelled: nothing was installed.", false);
            return;
        }
        if (st.stage == platform::OperationState::Stage::Failed) {
            set_line("projects-line", st.error.empty() ? "The install of engine " + engine_name({}, commit) + " failed: hub.log says why." : clean_line(st.error, 2000), true);
            return;
        }
        engines_dirty_ = true;
        new_.dirty = true;
        // a Cancel after the result came too late for the install, but not for what follows it
        if (st.cancel_asked) {
            set_line("projects-line", "Engine " + engine_name({}, commit) + " is installed; the project was not opened, since you cancelled.", false);
            return;
        }
        // installed: the project opens in the new engine, as the dialog promised
        open_project_row(folder, commit);
    };
    if (start_operation("Install engine " + engine_name({}, commit), {"engine", "install", "--commit", commit, "--feed", feed}, "engine", done, "projects-line"))
        set_line("projects-line", "", false);
}

bool HubApp::start_operation(std::string title, std::vector<std::string> args, std::string group, OperationDone done, std::string_view line) {
    platform::OperationDesc d;
    d.title = std::move(title);
    d.program_class = platform::ProgramClass::Engine;
    d.program = options_.hub_program;
    d.args = std::move(args);
    d.group = std::move(group);
    std::string error;
    const std::uint64_t id = ops_.start(d, error);
    if (id == 0) {
        set_line(line, error, true);
        return false;
    }
    watched_.push_back(Watched{id, std::move(done)});
    build_status();
    return true;
}

bool HubApp::still_runs(const platform::OperationState& o) const {
    return o.stage == platform::OperationState::Stage::Running || (ops_.running(o.group) && ops_.latest_id(o.group) == o.id);
}

bool HubApp::operation_running() const {
    if (packages_.writing || platforms_.writing || new_.writing) return true;
    for (const platform::OperationState& o : ops_.list())
        if (still_runs(o)) return true;
    return false;
}

void HubApp::watch_operations() {
    std::vector<std::pair<OperationDone, platform::OperationState>> ended;
    for (std::size_t i = 0; i < watched_.size();) {
        platform::OperationState st;
        const bool known = ops_.find(watched_[i].id, st);
        if (known && still_runs(st)) { ++i; continue; }
        if (known) ended.emplace_back(std::move(watched_[i].done), std::move(st));
        else if (watched_[i].id == feeds_op_) feeds_op_ = 0;
        watched_.erase(watched_.begin() + static_cast<std::ptrdiff_t>(i));
    }
    build_status();
    // after the list is settled, so a handler may start the next operation
    for (auto& [done, st] : ended)
        if (done) done(st);
}

void HubApp::build_status() {
    ui::Document& doc = document();
    ui::Element* box = doc.find("status-operation");
    if (box == nullptr) return;
    std::vector<platform::OperationState> running;
    for (const platform::OperationState& o : ops_.list())
        if (still_runs(o) && !start_shows(o.id)) running.push_back(o);
    std::vector<std::uint64_t> ids;
    std::vector<std::pair<std::string, double>> shown;
    for (const platform::OperationState& o : running) {
        ids.push_back(o.id);
        shown.emplace_back(operation_text(o), o.total > 0 ? 100.0 * static_cast<double>(o.done) / static_cast<double>(o.total) : 0.0);
    }
    const std::int64_t now = platform::monotonic_ns();
    const bool rows_changed = ids != status_ids_;
    // the rows draw only when they changed, and a moved step or bar at most every 100 ms
    if (!rows_changed && shown == status_shown_) {
        status_pending_ = false;
        return;
    }
    if (!rows_changed && now - status_drawn_ns_ < kStatusThrottleNs) {
        status_pending_ = true;
        return;
    }
    if (rows_changed) {
        // a row per running operation; its Cancel ends that one only
        box->clear_children();
        for (std::size_t n = 0; n < running.size(); ++n) {
            const std::string i = std::to_string(n);
            ui::Element& row = add_child(*box, "VisualElement", "status-operation-" + i, "hub-status-operation", {});
            add_child(row, "Label", "status-text-" + i, "hub-status-text", {});
            add_child(row, "ProgressBar", "status-progress-" + i, "hub-status-progress", {});
            add_child(row, "Button", "status-cancel-" + i, "hub-button", "Cancel").on_click = [this, id = running[n].id](ui::Element&) { (void)ops_.cancel(id); };
        }
        status_ids_ = ids;
        box->toggle_class("hidden", running.empty());
    }
    for (std::size_t n = 0; n < shown.size(); ++n) {
        if (ui::Element* e = doc.find("status-text-" + std::to_string(n))) e->set_text(shown[n].first);
        if (ui::Element* e = doc.find("status-progress-" + std::to_string(n))) e->set_value(shown[n].second);
    }
    status_shown_ = std::move(shown);
    status_drawn_ns_ = now;
    status_pending_ = false;
    main_window().dirty = true;
}

void HubApp::cancel_operations() {
    // every run is cancelled first, then each waited for within one bound, so a quit never hangs on them in turn
    std::vector<std::pair<std::uint64_t, std::string>> cancelled;
    for (const platform::OperationState& o : ops_.list())
        if (still_runs(o) && ops_.cancel(o.id)) cancelled.emplace_back(o.id, o.title);
    const std::int64_t deadline = platform::monotonic_ns() + 5'000'000'000;
    for (const auto& [id, title] : cancelled) {
        platform::OperationState ended;
        const int left_ms = static_cast<int>(std::max<std::int64_t>(0, (deadline - platform::monotonic_ns()) / 1'000'000));
        if (!ops_.wait(id, left_ms, ended)) core::emit(core::Severity::Warning, "hub", "quit: " + title + " did not end within 5 s of its cancel");
    }
}

void HubApp::show_quit_dialog(bool show) {
    quit_asked_ = show;
    if (show) {
        std::vector<std::string> titles;
        for (const platform::OperationState& o : ops_.list())
            if (still_runs(o)) titles.push_back(clean_line(o.title, 200));
        std::string text;
        if (!titles.empty())
            text = titles.size() == 1 ? titles.front() + " is running: cancel it and quit, or keep it running in the window."
                                      : std::to_string(titles.size()) + " operations are running: cancel them and quit, or keep them running in the window.";
        // a package removal writes the project or the store: it is never ended, the quit waits for it with the window hidden
        const auto writing = [&](bool on, const std::string& title) {
            if (on)
                text += (text.empty() ? std::string() : " ") + clean_line(title, 200) + " is running and is never ended in the middle: the Hub quits when it has ended" +
                        (titles.empty() ? ", or keep it running in the window." : ".");
        };
        writing(packages_.writing, packages_.write_title);
        writing(platforms_.writing, platforms_.write_title);
        writing(new_.writing, new_.write_title);
        if (ui::Element* e = document().find("quit-text")) e->set_text(text);
        if (ui::Element* e = document().find("quit-cancel")) e->set_text(titles.empty() ? "Quit when it has ended" : titles.size() == 1 ? "Cancel it and quit" : "Cancel them and quit");
    }
    if (ui::Element* e = document().find("quit-scrim")) e->toggle_class("hidden", !show);
    if (show) focus_when_shown("quit-keep");
    main_window().dirty = true;
}

void HubApp::request_quit() {
    if (!operation_running()) {
        host_.request_quit();
        return;
    }
    if (batch_run()) {
        cancel_operations();
        host_.request_quit();
        return;
    }
    close_menu();
    show_quit_dialog(true);
}

void HubApp::close_dialog() {
    if (ui::Element* e = document().find("dialog-scrim")) e->add_class("hidden");
    dialog_commit_.clear();
    main_window().dirty = true;
}

void HubApp::show_folder(const std::string& folder, std::string_view line) {
    shown_folder_ = folder;
    if (!options_.person || options_.headless || batch_run()) return;
    if (!platform::open_in_default_app(folder)) set_line(line, "The system's file manager did not open " + folder, true);
}

void HubApp::remove_project(const std::string& folder) {
    if (!forget_project(options_.state, folder)) set_line("projects-line", "The project list stays as it is: hub.log says why.", true);
    if (selected_ == folder) selected_.clear();
    // the button that asked is a child of the rows: they are built again in the next frame, not inside its click
    rows_dirty_ = true;
}

}  // namespace jage::hub
