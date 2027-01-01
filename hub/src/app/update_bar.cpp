// The Hub's own update in the window: the background check, the "is ready" line with Restart to update, About's
// update channel and the versions a person may go back to.
#include <string>
#include <vector>

#include "app/elements.hpp"
#include "app/hub_app.hpp"
#include "self_update.hpp"
#include "settings.hpp"
#include "jage/build/hub_package.hpp"
#include "jage/core/diagnostics.hpp"
#include "jage/platform/process.hpp"
#include "jage/platform/time.hpp"
#include "state.hpp"

namespace jage::hub {

void HubApp::wire_update() {
    ui::Document& doc = document();
    if (ui::Element* e = doc.find("status-update-restart")) e->on_click = [this](ui::Element&) { restart_to_update(); };
    for (const char* id : {"about-download", "install-download", "status-update-download"})
        if (ui::Element* e = doc.find(id)) e->on_click = [this](ui::Element&) { open_download_page(); };
    if (ui::Element* e = doc.find("about-channel-change")) {
        e->on_click = [this](ui::Element&) {
            const bool nightly = update_setup(options_.state, options_.home).channel == "nightly";
            if (!write_setting(options_.state, "channel", core::json::Value(nightly ? "stable" : "nightly"))) set_line("about-update", "The channel could not be saved: hub.log says why.", true);
            refresh_about();
        };
    }
}

void HubApp::check_hub_update_at_start() {
    if (!options_.reads_feeds || batch_run() || options_.identity.build_folder || !hub::check_feeds(read_settings(options_.state))) return;
    check_hub_update();
}

void HubApp::open_download_page() {
    opened_address_ = std::string(hub_download_page());
    if (options_.person && !options_.headless && !batch_run()) (void)platform::open_in_default_app(opened_address_);
}

void HubApp::check_hub_update() {
    // a trial's next version is on no page
    const bool by_setup = options_.identity.setup_updates;
    if (hub_check_op_ != 0 || (by_setup && trial_hub(options_.identity))) return;
    hub_checked_ns_ = platform::wall_ns();
    const auto done = [this, by_setup](const platform::OperationState& st) {
        hub_check_op_ = 0;
        if (st.stage != platform::OperationState::Stage::Succeeded) {
            if (st.stage == platform::OperationState::Stage::Failed) {
                core::emit(core::Severity::Warning, "hub", "update check: " + clean_line(st.error, 2000));
                set_line("about-update", clean_line(st.error, 2000), true);
            }
            return;
        }
        const core::json::Value* ready = st.result.find(by_setup ? "offer" : "ready");
        const core::json::Value* version = ready != nullptr && ready->type() == core::json::Type::Object ? ready->find("version") : nullptr;
        if (version == nullptr || version->type() != core::json::Type::String) {
            set_line("about-update", "No newer JAGE Hub is offered.", false);
            return;
        }
        (by_setup ? hub_newer_ : hub_ready_) = clean_word(version->as_string());
        // the engines the offered Hub no longer speaks to, each with what stays possible
        std::string outside;
        if (const core::json::Value* lines = (by_setup ? &st.result : ready)->find("engines_outside"); lines != nullptr && lines->type() == core::json::Type::Array)
            for (const core::json::Value& l : lines->as_array())
                if (l.type() == core::json::Type::String) outside += "; " + clean_line(l.as_string(), 400);
        if (by_setup) {
            show_update_notice("JAGE Hub " + hub_newer_ + " is there" + outside, false);
            set_line("about-update", "JAGE Hub " + hub_newer_ + " is there: its setup program is on the download page" + (outside.empty() ? std::string(".") : outside + "."), false);
            return;
        }
        show_update_notice("JAGE Hub " + hub_ready_ + " is ready" + outside, false);
        set_line("about-update", "JAGE Hub " + hub_ready_ + " is ready: Restart to update in the status bar takes it" + (outside.empty() ? std::string(".") : outside + "."), false);
    };
    const std::vector<std::string> args = by_setup ? std::vector<std::string>{"hub", "check", "--progress"} : std::vector<std::string>{"hub", "update", "--download-only", "--progress"};
    if (start_operation("Check for a JAGE Hub update", args, "hub-update", done, "about-update")) hub_check_op_ = watched_.back().id;
}

void HubApp::restart_to_update() {
    if (operation_running()) {
        show_update_notice("No update is applied while an operation runs: let it end, then Restart to update.", true);
        return;
    }
    restart_requested_ = true;
    main_window().dirty = true;
}

void HubApp::show_update_notice(std::string_view text, bool error) {
    ui::Document& doc = document();
    if (ui::Element* bar = doc.find("status-update")) bar->toggle_class("hidden", text.empty());
    if (ui::Element* line = doc.find("status-update-text")) {
        line->set_text(std::string(text));
        line->toggle_class("hub-line-error", error);
    }
    if (ui::Element* restart = doc.find("status-update-restart")) restart->toggle_class("hidden", hub_ready_.empty() || error);
    if (ui::Element* download = doc.find("status-update-download")) download->toggle_class("hidden", hub_newer_.empty() || error);
    main_window().dirty = true;
}

void HubApp::build_hub_versions() {
    ui::Document& doc = document();
    const UpdateSetup setup = update_setup(options_.state, options_.home);
    const bool by_setup = options_.identity.setup_updates, trial = trial_hub(options_.identity);
    if (ui::Element* e = doc.find("about-channel")) {
        e->set_text(by_setup                     ? std::string(trial ? kTrialUpdates : kSetupUpdates)
                    : setup.channel == "nightly" ? "Update channel: nightly, which takes every green night and the stable releases."
                                                 : "Update channel: stable, which takes the releases only.");
    }
    if (ui::Element* e = doc.find("about-channel-change")) {
        e->set_text(setup.channel == "nightly" ? "Take stable releases only" : "Take nightly builds");
        e->toggle_class("hidden", by_setup);
    }
    if (ui::Element* e = doc.find("about-download")) e->toggle_class("hidden", !by_setup || trial);
    // a Hub in a build folder never updates itself, so it shows no channel and no versions
    if (ui::Element* e = doc.find("about-updates")) e->toggle_class("hidden", options_.identity.build_folder);
    ui::Element* list = doc.find("about-versions");
    if (list == nullptr) return;
    list->clear_children();
    std::vector<build::InstalledHub> hubs;
    std::vector<std::string> problems;
    std::string error;
    (void)build::list_hubs(options_.home, hubs, problems, error);
    core::json::Value state;
    (void)read_update_state(options_.home, state, error);
    const core::json::Value* held = state.find("held");
    const auto is_held = [&](const build::InstalledHub& x) {
        if (held == nullptr || held->type() != core::json::Type::Array) return false;
        for (const core::json::Value& r : held->as_array()) {
            const core::json::Value* v = r.type() == core::json::Type::Object ? r.find("version") : nullptr;
            const core::json::Value* c = r.type() == core::json::Type::Object ? r.find("commit") : nullptr;
            if (v != nullptr && c != nullptr && v->type() == core::json::Type::String && c->type() == core::json::Type::String && v->as_string() == x.manifest.hub_version &&
                c->as_string() == x.manifest.hub_commit)
                return true;
        }
        return false;
    };
    std::size_t n = 0;
    for (const build::InstalledHub& x : hubs) {
        if (x.manifest.hub_version == setup.running.version && x.manifest.hub_commit == setup.running.commit) continue;
        const std::string i = std::to_string(n++), version = x.manifest.hub_version;
        ui::Element& row = add_child(*list, "VisualElement", "about-version-" + i, "hub-engine-row", {});
        add_child(row, "Label", "about-version-text-" + i, "hub-detail", "JAGE Hub " + clean_word(version) + " (" + clean_word(x.manifest.hub_commit) + ")" + (x.current ? ", current" : "") +
                                                                                     (is_held(x) ? ", held back until a newer build is offered" : ""));
        add_child(row, "Button", "about-version-use-" + i, "hub-button", "Use this version").on_click = [this, version](ui::Element&) {
            start_operation("Use JAGE Hub " + version, {"hub", "use", version}, "hub-update", [this, version](const platform::OperationState& st) {
                if (st.stage == platform::OperationState::Stage::Succeeded) {
                    // a newer version left by hand waits until the source offers a build above it
                    std::string held;
                    if (const core::json::Value* h = st.result.find("held"); h != nullptr && h->type() == core::json::Type::Array)
                        for (const core::json::Value& v : h->as_array())
                            if (v.type() == core::json::Type::String) held += (held.empty() ? " " : ", ") + clean_word(v.as_string());
                    set_line("about-update", "JAGE Hub " + version + " is current from the next start." +
                                                 (held.empty() ? std::string() : " Held back until a newer build is offered:" + held + "."), false);
                    hub_ready_.clear();
                    hub_newer_.clear();
                    show_update_notice({}, false);
                }
                else set_line("about-update", st.error.empty() ? "The switch did not happen: hub.log says why." : clean_line(st.error, 2000), true);
                refresh_about();
            }, "about-update");
        };
    }
    list->toggle_class("hidden", n == 0);
}

}  // namespace jage::hub
