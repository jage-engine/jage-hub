#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app/background.hpp"
#include "app/new_project_page.hpp"
#include "app/thumbnails.hpp"
#include "engines.hpp"
#include "first_install.hpp"
#include "app/packages_page.hpp"
#include "app/platforms_page.hpp"
#include "app/start_card.hpp"
#include "identity.hpp"
#include "manual.hpp"
#include "projects.hpp"
#include "jage/platform/dialog.hpp"
#include "jage/platform/file.hpp"
#include "jage/platform/operations.hpp"
#include "jage/platform/window.hpp"
#include "jage/ui/shortcut.hpp"
#include "jage/ui/window_host.hpp"

namespace jage::hub {

// Where a window of `width` x `height` points opens: whole inside the display's work area and in its middle, never below the smallest size.
// `pixels`: the desktop counts pixels (Windows, X11) and not points (macOS).
struct WindowPlace {
    std::int32_t x = 0, y = 0;
    std::uint32_t width = 0, height = 0;
};
[[nodiscard]] WindowPlace place_window(const platform::DisplayInfo& display, std::uint32_t width, std::uint32_t height, bool pixels);

// The Hub's window: hub.uxml on a ui::WindowHost with the rail, the pages and the menus.
class HubApp {
public:
    // the window opens at the design's size and keeps every page laid out down to its minimum, in points
    static constexpr std::uint32_t kDefaultWidth = 1280, kDefaultHeight = 800, kMinimumWidth = 900, kMinimumHeight = 600;
    static constexpr float kTemplateMinWidth = 290.0f, kGuideMinWidth = 220.0f, kTopicMinWidth = 220.0f, kGridGap = 16.0f;
    struct Options {
        std::string state;  // the per-user state folder
        std::string data;   // share/jage-hub
        bool headless = false;
        bool person = false;  // a person's window: it serves the request folder and keeps its page in settings.json
        std::string home;     // the engine home; empty: engine_home()
        Identity identity;    // what About and Learn show of this program; an empty version: compiled_identity()
        std::string hub_program;  // the console program the window's operations run; empty: console_program()
        bool reads_feeds = false;  // a person's window with a display: it reads the feeds by itself (reads_feeds_unasked)
        Limits limits{};           // the limits of the New project page's engine calls
        std::function<std::int64_t()> now_ns = nullptr;  // the New project page's clock; empty: platform::monotonic_ns
        StartWay way = StartWay::Run;     // Install: the install page in place of the rail
        InstallSource install{};          // what Install installs
        Launch launch = nullptr;          // how the installed Hub is started; empty: system_launch()
        platform::IntegrationRoots roots = hub_integration_roots();  // where the system entries go
        FreeBytes free_bytes = nullptr;   // the volume's free bytes; empty: platform::free_disk_bytes
        std::int64_t installed_at_ns = 0;  // the wall time Install was pressed in the copy that installed this Hub
        std::function<void()> release_instance = nullptr;  // lets the instance lock go before the installed Hub starts
        bool types_paths = false;  // paths are typed in the window's own dialog, as on a system without a file chooser
        bool menu_entry = false;   // About offers the applications menu entry (Linux)
    };
    explicit HubApp(Options options);
    ~HubApp();
    HubApp(const HubApp&) = delete;
    HubApp& operator=(const HubApp&) = delete;

    // The data folder checked, the host up, the markup loaded and wired; false with a sentence that names what is missing.
    [[nodiscard]] bool init(std::string& error);

    void show_page(std::string_view id);  // an unknown id is left alone
    [[nodiscard]] const std::string& page() const noexcept { return page_; }
    // The page a start opens on: the requested one, else the Engines page while no engine is installed, else the person's last page.
    [[nodiscard]] std::string start_page(std::string_view requested, std::string_view last) const;

    // The Projects page: the list, its rows and their actions.
    void refresh_projects();
    [[nodiscard]] const std::vector<ProjectEntry>& projects() const noexcept { return projects_; }
    [[nodiscard]] const std::vector<InstalledEngineRef>& engines() const noexcept { return engines_; }
    bool select_project(std::string_view folder);  // the row of `folder` selected and focused; false when it is not listed
    [[nodiscard]] const std::string& selected_project() const noexcept { return selected_; }
    // An editor on it, in the background; dropped while an open of it runs, refused while the editor this window started on it runs.
    void open_project_row(const std::string& folder, const std::string& engine);
    [[nodiscard]] std::uint32_t running_editor(std::string_view folder) const;  // the process of the editor this window started on it, 0 when none runs
    void open_folder();                                                           // the folder dialog, then the folder added and opened
    [[nodiscard]] const std::string& packages_project() const noexcept { return packages_project_; }
    [[nodiscard]] const std::string& shown_folder() const noexcept { return shown_folder_; }
    [[nodiscard]] const std::string& dialog_commit() const noexcept { return dialog_commit_; }
    // The window's operations: the dialog's install runs as `engine install --progress` of the console program.
    [[nodiscard]] const platform::Operations& operations() const noexcept { return ops_; }
    [[nodiscard]] bool operation_running() const;
    // Until its process ended: its result comes before that, and its group takes no other operation until then.
    [[nodiscard]] bool still_runs(const platform::OperationState& o) const;
    // The Learn page: the manual of the chosen engine; `commit` names it, empty the current one.
    void set_learn_engine(std::string_view commit);
    [[nodiscard]] const std::string& learn_engine() const noexcept { return learn_engine_; }
    [[nodiscard]] const Manual& manual() const noexcept { return manual_; }
    [[nodiscard]] const std::string& opened_page() const noexcept { return opened_page_; }
    void open_manual(std::int64_t number);  // 0: the index; a person's window opens it in the program for HTML files
    void open_guide(const std::string& id);  // a guide of the manual, checked and opened as open_manual opens a chapter
    // The Engines page: the installed engines with their start check, what the feeds offer, the feeds.
    void refresh_engines();
    // Reads the configured feeds as the operation `engine list --feeds` of the console program; nothing is read without a feed.
    void check_feeds();
    [[nodiscard]] const std::vector<EngineRow>& engine_rows() const noexcept { return engine_rows_; }
    [[nodiscard]] const Available& available() const noexcept { return available_; }
    [[nodiscard]] bool feeds_read() const noexcept { return feeds_read_; }
    // The person's start: one feed check when the window reads feeds by itself, the switch is on, a feed is configured and no batch runs.
    void check_feeds_at_start();
    // The read when the Engines page is shown (section 5): in a window that reads feeds by itself, with a feed configured, no batch, no check running.
    void read_feeds_on_open();
    // The Hub's own update, at a person's start and every 24 hours: `hub update --download-only`, then "JAGE Hub <version> is ready" with
    // Restart to update, which ends the window so its process applies the version. With `setup_updates` `hub check` and the download page.
    void check_hub_update();
    // The page the JAGE Hub's files are downloaded from, opened in a person's browser; opened_address() is the address asked for last.
    void open_download_page();
    [[nodiscard]] const std::string& opened_address() const noexcept { return opened_address_; }
    void check_hub_update_at_start();
    void restart_to_update();
    void show_update_notice(std::string_view text, bool error);
    [[nodiscard]] const std::string& hub_ready() const noexcept { return hub_ready_; }
    [[nodiscard]] const std::string& hub_newer() const noexcept { return hub_newer_; }  // the version the download page has
    [[nodiscard]] bool restart_requested() const noexcept { return restart_requested_; }
    // The Platforms page: the chosen engine's platforms, their modules, findings and devices.
    void set_platforms_engine(std::string_view commit);
    [[nodiscard]] const PlatformsView& platforms() const noexcept { return platforms_; }
    // The New project page: the chosen engine's gallery, the live check of the name and the location, Create.
    void set_new_engine(std::string_view commit);
    [[nodiscard]] const NewProjectView& new_project() const noexcept { return new_; }
    [[nodiscard]] const Thumbnails& thumbnails() const noexcept { return *thumbnails_; }
    // The first install: the page in place of the rail, Install, then the installed Hub started and this window ended.
    [[nodiscard]] bool install_page() const noexcept { return options_.way == StartWay::Install; }
    void start_install();
    [[nodiscard]] bool installing() const noexcept { return installing_; }
    [[nodiscard]] bool installed() const noexcept { return installed_; }
    // The installed Hub's first start: the Engines page with its one Install button, or the feed dialog of a Hub without a public source.
    void ask_for_feed();
    // The first start (docs/development.md "The first start"): no engine is installed and the public source is the only feed.
    [[nodiscard]] bool first_start() const;
    [[nodiscard]] const StartState& start() const noexcept { return start_; }
    // About's Uninstall: what goes named and confirmed, the engines asked for a second time, then removed; never a project.
    void ask_uninstall();
    [[nodiscard]] bool uninstalled() const noexcept { return uninstalled_; }
    // Background work runs; a test pumps frames until it ended.
    [[nodiscard]] bool busy() const { return background_.busy() || operation_running(); }

    void open_menu(std::string_view id);  // "file", "window", "help"
    void close_menu();
    [[nodiscard]] const std::string& open_menu_id() const noexcept { return menu_; }
    bool run_shortcut(const ui::Shortcut& pressed);

    // Reads the request folder: each request's page is shown and the window asked to come forward.
    void poll_requests();
    [[nodiscard]] std::uint64_t focus_requests() const noexcept { return focus_requests_; }

    // Requests once a second, then the host's events and paints; false once the person quit.
    bool frame(float dt);
    [[nodiscard]] double idle_wait() const;
    void set_size(std::uint32_t width, std::uint32_t height);
    void open_on_display(std::uint32_t width, std::uint32_t height);  // set_size and place_window on the primary display
    void set_dpi(float scale) { host_.set_dpi(scale); }
    // Quits; while an operation runs it asks first (cancel it and quit, or keep it running), and a batch run cancels it.
    void request_quit();
    [[nodiscard]] bool quit_asked() const noexcept { return quit_asked_; }
    [[nodiscard]] bool screenshot(std::vector<std::uint8_t>& out, std::string& error);

    [[nodiscard]] ui::WindowHost& host() noexcept { return host_; }
    [[nodiscard]] ui::HostWindow& main_window() noexcept { return host_.main_window(); }
    [[nodiscard]] ui::Document& document() noexcept { return *host_.main_window().doc; }

private:
    void wire();
    void place_menu();
    void set_line(std::string_view element, std::string_view text, bool error);
    void build_project_rows();
    void open_chosen_folder(const std::string& folder);
    void open_with_menu(std::size_t row);
    void open_row_menu(std::size_t row);
    void show_row_popup(std::string_view id, std::string_view button_name);
    void run_row_action(std::string_view action);  // "packages", "show", "remove" on the row the row menu opened for
    void show_engine_dialog(const OpenResult& r);
    // The engine the project file names, installed from the feed that offers it, then the project opens in it; without an offer the dialog.
    void install_named_engine(const OpenResult& r);
    void close_dialog();
    void start_install(const std::string& folder, const std::string& commit, const std::string& feed);
    // An operation of the console program in `group`; `done` runs on the window's thread when it ended.
    using OperationDone = std::function<void(const platform::OperationState&)>;
    bool start_operation(std::string title, std::vector<std::string> args, std::string group, OperationDone done, std::string_view line);
    void watch_operations();
    void build_status();
    void build_engine_rows();
    void build_available_rows();
    void build_feed_rows();
    void engine_action(std::string_view action, const std::string& commit);
    void install_offer(const std::string& commit, const std::string& feed);
    void start_engine_install(const std::string& commit, const std::string& feed, const std::vector<std::string>& platforms);
    void install_engine_file();
    void install_engine_from(const std::string& file);
    // A file or a folder of the person: the system's chooser, else its path typed in the window's own dialog; `use` runs with what was given.
    void ask_path(platform::FileDialogDesc desc, bool folder, std::function<void(const std::string&)> use);
    void use_typed_path();
    // the focus of a dialog that opens now: an element takes it once its style shows it, after the next frame
    void focus_when_shown(std::string_view name);
    void close_path_dialog();
    void wire_paths();
    // An engine file dropped on the window installs as Install from file does; what refuses the drop, empty when nothing does.
    [[nodiscard]] std::string drop_refusal(const std::vector<std::string>& files) const;
    void change_menu_entry();
    void show_menu_entry();
    void engine_done(const platform::OperationState& st, std::string_view what);
    void show_box(std::string_view text, const std::vector<std::string>& lines, std::string_view ok, bool cancel, std::function<void()> on_ok);
    void close_box();
    // A box with a third button between Cancel and OK, which runs `on_other`.
    void show_choice(std::string_view text, const std::vector<std::string>& lines, std::string_view ok, std::string_view other, std::function<void()> on_ok,
                     std::function<void()> on_other);
    void build_install_page();
    void ask_uninstall_engines();
    void run_uninstall_now(bool engines_too);
    void wire_start();
    void press_start();
    void start_newest(const Offer& o);
    void start_file(const std::string& file);
    void run_start_operation(std::string title, std::vector<std::string> args, bool from_file);
    void start_list_read(bool ok);  // the answer of a feed check the card waits for
    void measure_partial();
    void sync_start();
    [[nodiscard]] StartCard start_card() const;
    [[nodiscard]] const Offer* newest_public() const;
    [[nodiscard]] bool start_shows(std::uint64_t operation) const;  // the card shows it, so the status bar does not
    // A library refusal in plain words, the library's own in hub.log; `server` empty: the public source's.
    [[nodiscard]] std::string plain_refusal(std::string_view what, std::string_view sentence, std::string_view server);
    void show_feed_dialog();
    void close_feed_dialog();
    void feed_added(bool ok, const std::string& sentence);
    void remove_feed_row(const std::string& name);
    void show_quit_dialog(bool show);
    void cancel_operations();
    void opened(const OpenResult& r);
    void show_folder(const std::string& folder, std::string_view line = "projects-line");
    void remove_project(const std::string& folder);
    void watch_projects_file();
    void refresh_learn();
    void build_learn();
    void build_learn_guides(ui::Element& list);
    void build_learn_topics(ui::Element& list);
    void build_learn_reference(ui::Element& list);
    void sync_placeholders();
    void keep_minimum_size();
    bool fit_grids();
    void build_template_filter();
    [[nodiscard]] bool template_shown(const TemplateCard& t) const;
    std::string learn_search_, learn_topic_, template_filter_ = "All", template_search_;
    std::optional<bool> learn_reference_open_;  // unset: open while the engine names no guides
    std::vector<std::string> tech_open_;  // the platforms whose technical details are open
    void refresh_about();
    void wire_packages();
    void refresh_packages();
    void build_packages();
    void reset_package_view(const std::string& folder);
    void package_line(std::string_view text, bool error);
    [[nodiscard]] bool package_changing() const;
    void select_package(const std::string& name);
    void check_package_feeds();
    void cancel_feed_reads();
    void use_key_file(std::size_t row);
    void start_package_op(std::string_view feature, Params p, std::string title);
    // A removal from the project or the store: queries with the fix limit, one after the other, off the window's thread.
    void run_package_write(std::string_view feature, std::vector<Params> calls, std::string what);
    void sweep_store();
    void ask_update_all();
    void wire_update();
    void build_hub_versions();
    void wire_platforms();
    void refresh_platforms();
    void build_platforms();
    void look_for_devices(const std::string& platform);
    void check_device(const std::string& platform, const std::string& id);  // a person's press: the one line that names a device
    void platform_line(std::string_view text, bool error);
    void platform_install(const std::string& platform, RowAction action);
    void show_licence_dialog();
    void close_licence_dialog();
    void accept_licences();
    // The tools install that follows a runtime install of the same chain, with the acceptance the person gave.
    struct AfterRuntime {
        std::string platform;
        std::vector<std::string> accept;
    };
    void start_platform_op(const std::shared_ptr<EngineClient>& client, std::string_view feature, Params p, std::string title, AfterRuntime after);
    void read_platform_doctor(std::uint64_t generation);
    void forget_devices();
    void cancel_platform_reads();
    void platform_verify(const std::string& platform);
    void platform_remove(const std::string& platform);
    void platform_fix(const PlatformRow& row, const Finding& f);
    void wire_new_project();
    void refresh_new_project();
    void settle_new_engines();
    void read_new_gallery(const InstalledEngineRef& engine, const std::shared_ptr<EngineClient>& client);
    void build_new_project();
    void load_picture(const std::string& source, const std::string& file, std::uint32_t width, std::uint32_t height);
    void load_next_pictures();
    void set_new_location(std::string text);
    void select_template(const std::string& id);
    [[nodiscard]] NewProjectView::Asked new_asked() const;
    void new_form_changed();
    [[nodiscard]] bool new_project_ready() const;
    void update_new_form();
    void poll_new_check();
    [[nodiscard]] double new_project_wait() const;  // seconds until the page's next step, negative when it waits on nothing
    void create_new_project();
    void cancel_new_reads();
    void new_line(std::string_view text, bool error, std::string_view folder = {});
    [[nodiscard]] std::int64_t now_ns() const { return options_.now_ns(); }
    Options options_;
    ui::WindowHost host_;
    std::string page_, menu_;
    Background background_;
    std::vector<ProjectEntry> projects_;
    std::vector<InstalledEngineRef> engines_;
    std::string projects_text_, selected_, search_, packages_project_, shown_folder_;
    std::string dialog_folder_, dialog_commit_, dialog_feed_;
    platform::Operations ops_;
    struct Watched {
        std::uint64_t id = 0;
        OperationDone done;
    };
    std::vector<Watched> watched_;
    std::vector<std::uint64_t> status_ids_;
    std::vector<std::pair<std::string, double>> status_shown_;  // each row's text and bar as drawn
    std::int64_t status_drawn_ns_ = 0;
    bool status_pending_ = false;  // a row moved within the throttle: drawn once it passed
    std::vector<EngineRow> engine_rows_;
    std::vector<std::string> engine_problems_;
    Available available_;
    bool feeds_read_ = false, engines_loading_ = false, engines_dirty_ = false;
    std::uint64_t feeds_op_ = 0;
    StartState start_;
    std::function<void()> box_ok_, box_other_;
    bool installing_ = false, installed_ = false, uninstalling_ = false, uninstalled_ = false;
    bool box_open_ = false, feed_dialog_open_ = false, path_open_ = false, path_folder_ = false;
    std::function<void(const std::string&)> path_use_;
    std::string focus_name_;
    std::string feed_token_file_;
    std::vector<std::string> opening_;
    struct Editor {
        std::string folder, commit;
        std::uint32_t pid = 0;
    };
    std::vector<Editor> editors_;
    bool quit_asked_ = false;
    std::vector<std::string> row_folders_;
    std::string row_menu_folder_;
    bool rows_dirty_ = false, search_dirty_ = false;
    std::string learn_engine_, learn_loading_, opened_page_, opened_address_;
    Manual manual_;
    bool learn_dirty_ = false, open_index_when_read_ = false;
    std::uint64_t focus_requests_ = 0;
    std::int64_t last_poll_ns_ = 0;
    bool first_paint_logged_ = false;
    PackagesView packages_;
    std::uint64_t hub_check_op_ = 0;
    std::int64_t hub_checked_ns_ = 0;
    std::string hub_ready_, hub_newer_;
    bool restart_requested_ = false;
    PlatformsView platforms_;
    NewProjectView new_;
    std::shared_ptr<Thumbnails> thumbnails_ = std::make_shared<Thumbnails>();
};

// A person's window runs until it is quit, any other for `frames` frames, then writes `screenshot` when named.
struct WindowRun {
    std::string page;
    int frames = -1;
    std::string screenshot;
    std::uint32_t width = HubApp::kDefaultWidth, height = HubApp::kDefaultHeight;
    float scale = 0;
    bool headless = false;
    bool person = false;
    platform::FileLock* instance = nullptr;  // a person's window releases it as soon as it stops reading requests
    std::string project;                     // a project folder the Projects page selects
    std::string engine;                      // the engine the engine pages (Learn) show
    std::string after_update;                // a new version's token: confirmed after the first paint and the Hub's own check
    std::string notice;                      // shown in the status bar at the start, such as a version that did not take over
    bool* restart_for_update = nullptr;      // set when the person pressed Restart to update
    StartWay way = StartWay::Run;            // Install: the install page of a Hub outside the home
    InstallSource install{};
    bool add_feed = false;                   // the installed Hub's first start asks for a feed
    bool uninstall = false;                  // the Windows uninstall entry: About with Uninstall asked
    std::int64_t installed_at_ns = 0;
    std::string open_switch{};               // the token of a switch to this version nobody watches (open_switch_token): confirmed as after_update, a refusal is only logged
};
// The line after Update to, built from the operation's result: the engine it made current or nothing newer, each platform's state with its
// detail, the engines it removed and its warnings.
[[nodiscard]] std::string update_text(const core::json::Value& result);
// A library sentence as the window shows it: the console's options named as the dialog's fields.
[[nodiscard]] std::string window_sentence(std::string_view sentence);

// Whether the window of `run` reads feeds by itself, at its start and when the Engines page opens: a person's window with a display, never a
// headless, a counted (--frames) or a screenshot run.
[[nodiscard]] bool reads_feeds_unasked(const WindowRun& run) noexcept;
int run_window(std::string_view state, const WindowRun& run, bool json);

// A start error goes to hub.log (and stderr in a terminal), in a person's run with a display also into the fatal message box.
void report_start_error(std::string_view error, bool person);

}  // namespace jage::hub
