// The first install and the uninstall in the window: the install page of a Hub outside
// the home, the hand-over to the installed Hub, About's Uninstall with its two confirmations.
#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "app/elements.hpp"
#include "app/hub_app.hpp"
#include "commands/run.hpp"
#include "engine_client.hpp"
#include "identity.hpp"
#include "pages/pages.hpp"
#include "platforms.hpp"
#include "jage/core/diagnostics.hpp"
#include "jage/core/version.hpp"
#include "jage/platform/file.hpp"
#include "jage/platform/process.hpp"
#include "jage/platform/time.hpp"

namespace jage::hub {

namespace {

// the version a person reads, without the build's commit
std::string plain_version(std::string_view v) { return std::string(v.substr(0, v.find('+'))); }

std::string spaced(std::string_view sentence) { return sentence.empty() ? std::string() : " " + std::string(sentence); }

std::string listed(const std::vector<std::string>& items, std::string_view none) {
    if (items.empty()) return std::string(none);
    std::string text;
    for (const std::string& i : items) text += (text.empty() ? "" : ", ") + clean_word(i);
    return text;
}

}  // namespace

void HubApp::build_install_page() {
    ui::Document& doc = document();
    for (const char* id : {"menubar", "rail"})
        if (ui::Element* e = doc.find(id)) e->add_class("hidden");
    for (const Page& p : pages())
        if (ui::Element* e = doc.find("page-" + std::string(p.id))) e->remove_class("current");
    if (ui::Element* e = doc.find("page-install")) e->add_class("current");
    page_ = "install";
    const std::string hubs = platform::join(options_.home, "hub");
    // a trial setup trusts the development key: it carries no vendor signature, so it takes no update
    const bool trial = trial_hub(options_.identity), by_setup = !trial && options_.identity.setup_updates;
    if (ui::Element* e = doc.find("install-sub"); e != nullptr && (trial || by_setup))
        e->set_text("JAGE Hub installs the engine and keeps your projects together." + (trial ? " " + std::string(kTrialUpdates) : std::string()));
    set_line("install-updates", by_setup ? std::string(kSetupUpdates) : std::string(), false);
    if (ui::Element* e = doc.find("install-updates-row")) e->toggle_class("hidden", !by_setup);
    if (ui::Element* e = doc.find("install-home")) e->set_text("JAGE Hub " + plain_version(options_.identity.version) + " goes into " + hubs);
    std::uint64_t needed = 0, free = 0;
    std::string error;
    if (!install_bytes(options_.install, needed, error)) {
        set_line("install-line", error, true);
        if (ui::Element* e = doc.find("install-bytes")) e->set_text({});
    } else if (ui::Element* e = doc.find("install-bytes")) {
        std::string probe = options_.home;
        while (!probe.empty() && !platform::exists(probe) && platform::parent_path(probe) != probe) probe = std::string(platform::parent_path(probe));
        const bool known = options_.free_bytes(probe, free);
        e->set_text("It needs " + size_text(static_cast<std::int64_t>(needed)) + (known ? ", and " + size_text(static_cast<std::int64_t>(free)) + " are free." : "."));
    }
    focus_when_shown("install-start");
}

void HubApp::start_install() {
    if (installing_ || installed_ || !install_page()) return;
    installing_ = true;
    const std::int64_t pressed = platform::wall_ns();
    set_line("install-line", "Installing JAGE Hub " + plain_version(options_.identity.version) + " ...", false);
    struct Result {
        bool ok = false;
        std::string error;
        Installed installed;
    };
    auto result = std::make_shared<Result>();
    background_.run(
        [result, home = options_.home, from = options_.install, roots = options_.roots, free = options_.free_bytes] {
            Result& r = *result;
            std::string& error = r.error;
            if (from.kind == InstallKind::Bundle) {
                BundleInstall b{home, from.path, std::string(hub_version()), std::string(hub_build_commit()), build::hub_vendor_team(), true, system_bundle_code(), free};
                if (!install_bundle(b, r.installed, error)) return;
            } else if (from.kind == InstallKind::Resource) {
                std::vector<std::uint8_t> bytes;
                (void)setup_archive(bytes);
                if (!install_carried(home, bytes, free, r.installed, error)) return;
            } else if (from.kind == InstallKind::Archive) {
                if (!install_archive(home, from.path, free, r.installed, error)) return;
            } else {
                error = "this program carries nothing to install";
                return;
            }
            if (!integrate(home, core::build_platform(), roots, r.installed.entries, error)) {
                error = "JAGE Hub " + r.installed.version + " is installed, its system entries are not: " + error;
                return;
            }
            r.ok = true;
        },
        [this, result, pressed] {
            installing_ = false;
            // the installed Hub takes the instance lock, so this window lets it go before it starts that Hub
            if (result->ok) {
                if (options_.release_instance) options_.release_instance();
                const std::string args[] = {"--page", "engines", "--add-feed", "--installed-at", std::to_string(pressed)};
                result->ok = start_installed_hub(options_.home, args, options_.launch, result->error);
            }
            if (!result->ok) {
                core::emit(core::Severity::Warning, "hub", "install: " + result->error);
                set_line("install-line", result->error, true);
                return;
            }
            installed_ = true;
            core::emit(core::Severity::Info, "hub", "install: JAGE Hub " + result->installed.version + " installed into " + result->installed.folder + " and started");
            set_line("install-line", "JAGE Hub " + plain_version(result->installed.version) + " is installed and starts from " + result->installed.folder + "." + spaced(terminal_sentence(core::build_platform())), false);
            host_.request_quit();
        });
}

void HubApp::ask_for_feed() {
    if (page_ != "engines") show_page("engines");
    // the setup's window is gone by now, so the first start says it where it is read
    const std::string_view terminal = options_.installed_at_ns > 0 ? terminal_sentence(core::build_platform()) : std::string_view();
    std::vector<FeedRow> feeds;
    std::string error;
    if (configured_feeds(options_.home, feeds, error) && std::ranges::any_of(feeds, [](const FeedRow& f) { return f.open_source; })) {
        start_.note = std::string(terminal);
        return;
    }
    show_feed_dialog();
    if (!terminal.empty()) set_line("feed-line", terminal, false);
}

void HubApp::show_choice(std::string_view text, const std::vector<std::string>& lines, std::string_view ok, std::string_view other, std::function<void()> on_ok,
                         std::function<void()> on_other) {
    show_box(text, lines, ok, true, std::move(on_ok));
    box_other_ = std::move(on_other);
    if (ui::Element* e = document().find("box-other")) {
        e->set_text(other);
        e->remove_class("hidden");
    }
}

void HubApp::ask_uninstall() {
    if (uninstalling_ || uninstalled_) return;
    if (page_ != "about") show_page("about");
    // nothing goes from under a running operation or an editor started from the home's engines
    std::vector<std::string> blockers = uninstall_blockers(options_.home, options_.state);
    if (operation_running()) blockers.insert(blockers.begin(), "an operation of this window runs");
    if (!blockers.empty()) { set_line("about-uninstall-line", "JAGE Hub is not uninstalled while " + blockers.front() + ": let it end, then try again.", true); return; }
    UninstallPlan plan;
    std::string error;
    if (!plan_uninstall(options_.home, options_.state, false, plan, error)) { set_line("about-uninstall-line", error, true); return; }
    std::vector<std::string> lines{"JAGE Hub versions in " + plan.hub_folder + ": " + listed(plan.hub_versions, "none"),
                                   "Its settings, project list and log in " + plan.state};
    for (const std::string& k : plan.kept) lines.push_back("Kept: " + k);
    show_box("Uninstall JAGE Hub? It removes what is listed here; your projects are never removed.", lines, "Uninstall", true, [this] { ask_uninstall_engines(); });
}

void HubApp::ask_uninstall_engines() {
    UninstallPlan plan;
    std::string error;
    if (!plan_uninstall(options_.home, options_.state, true, plan, error)) { set_line("about-uninstall-line", error, true); return; }
    std::vector<std::string> lines{"Engines: " + listed(plan.engines, "none installed"), "The tool home: " + plan.tools, "The downloads: " + plan.downloads,
                                   "The rest of the export home " + plan.home + ": its feeds and export packages"};
    for (const std::string& k : plan.kept) lines.push_back("Kept: " + k);
    show_choice("Remove the engines too? Projects stay either way; Cancel removes nothing.", lines, "Remove them too", "Keep them", [this] { run_uninstall_now(true); },
                [this] { run_uninstall_now(false); });
}

void HubApp::run_uninstall_now(bool engines_too) {
    uninstalling_ = true;
#if defined(_WIN32)
    // a running program cannot be removed on Windows: a copy of the console program removes everything once this window ended
    const std::string folder = platform::join(platform::temp_directory(), "jage-hub-uninstall-" + std::to_string(platform::current_process_id()));
    const std::string copy = platform::join(folder, "jage-hub.exe");
    std::vector<std::uint8_t> bytes;
    std::string program = options_.hub_program;
    if (!platform::exists(program)) program = console_program();
    if (!platform::create_directories(folder) || !platform::read_file(program, bytes) || !platform::write_file(copy, bytes)) {
        uninstalling_ = false;
        set_line("about-uninstall-line", "cannot copy " + program + " to " + copy, true);
        return;
    }
    const std::string pid = std::to_string(platform::current_process_id());
    std::vector<std::string_view> args{"hub", "uninstall", "--after-process", pid};
    args.emplace_back(engines_too ? "--remove-engines" : "--keep-engines");
    if (options_.launch(copy, args) == 0) {
        uninstalling_ = false;
        set_line("about-uninstall-line", "cannot start " + copy, true);
        return;
    }
    core::emit(core::Severity::Info, "hub", "uninstall: " + copy + " removes JAGE Hub once this window ended");
    uninstalled_ = true;
    host_.request_quit();
#else
    set_line("about-uninstall-line", "Uninstalling JAGE Hub ...", false);
    struct Result {
        bool ok = false;
        std::string error;
        UninstallResult removed;
        UninstallPlan plan;
    };
    auto result = std::make_shared<Result>();
    background_.run(
        [result, home = options_.home, state = options_.state, roots = options_.roots, engines_too] {
            if (!plan_uninstall(home, state, engines_too, result->plan, result->error)) return;
            result->ok = run_uninstall(result->plan, roots, result->removed, result->error);
        },
        [this, result, note = outside_copy_note(core::build_platform(), options_.home, platform::executable_path())] {
            uninstalling_ = false;
            if (!result->ok) {
                show_box("The uninstall stopped: " + result->error, result->removed.failed, "Close", false, {});
                return;
            }
            uninstalled_ = true;
            std::vector<std::string> lines;
            for (const std::string& r : result->removed.removed) lines.push_back("Removed " + r);
            for (const std::string& k : result->plan.kept) lines.push_back("Kept " + k);
            // the window ends with this box however it is closed, and writes nothing more into the folders that went
            show_box("JAGE Hub is uninstalled." + (note.empty() ? std::string() : " " + note), lines, "Quit", false, [this] { host_.request_quit(); });
        });
#endif
}

}  // namespace jage::hub
