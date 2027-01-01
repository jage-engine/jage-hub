// What a person gives the window from the file system: a chosen or typed path, an engine file dropped on it.
#include <string>
#include <utility>
#include <vector>

#include "app/hub_app.hpp"
#include "new_project.hpp"
#include "projects.hpp"
#include "jage/platform/adapter.hpp"
#include "jage/platform/dialog.hpp"
#include "jage/platform/file.hpp"
#include "jage/ui/drag.hpp"
#include "state.hpp"

namespace jage::hub {

namespace {
constexpr std::string_view kEngineFile = ".jageexport";

std::string_view trimmed(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    return s;
}
}  // namespace

void HubApp::ask_path(platform::FileDialogDesc desc, bool folder, std::function<void(const std::string&)> use) {
    desc.parent = main_window().window;
    if (!options_.types_paths && (platform::dialog_answers_pending() > 0 || platform::has(platform::Capability::FileDialogs))) {
        std::vector<std::string> files(1);
        if ((folder ? platform::pick_folder_dialog(desc, files.front()) : platform::open_file_dialog(desc, files)) && !files.empty() && !files.front().empty()) use(files.front());
        return;
    }
    path_use_ = std::move(use);
    path_folder_ = folder;
    path_open_ = true;
    ui::Document& doc = document();
    if (ui::Element* e = doc.find("path-title")) e->set_text(desc.title);
    if (ui::Element* e = doc.find("path-text")) e->set_text(folder ? "Type or paste the folder's full path. ~/ stands for your home folder." : "Type or paste the file's full path. ~/ stands for your home folder.");
    if (ui::Element* e = doc.find("path-field")) e->set_text(desc.directory);
    set_line("path-line", "", false);
    if (ui::Element* e = doc.find("path-scrim")) e->remove_class("hidden");
    focus_when_shown("path-field");
}

void HubApp::use_typed_path() {
    const ui::Element* field = document().find("path-field");
    if (!path_open_ || field == nullptr) return;
    std::string path, refusal;
    if (!resolve_location(trimmed(field->text()), person_home(), path, refusal)) {
        set_line("path-line", refusal.empty() ? "A path is needed." : refusal + ".", true);
        return;
    }
    if (path_folder_ ? !platform::is_directory(path) : !platform::exists(path) || platform::is_directory(path)) {
        set_line("path-line", (path_folder_ ? "There is no folder " : "There is no file ") + clean_line(path, 2000) + ".", true);
        return;
    }
    const std::function<void(const std::string&)> use = std::move(path_use_);
    close_path_dialog();
    if (use) use(path);
}

void HubApp::close_path_dialog() {
    path_open_ = false;
    path_use_ = {};
    if (ui::Element* e = document().find("path-scrim")) e->add_class("hidden");
    document().focus(nullptr);
    main_window().dirty = true;
}

std::string HubApp::drop_refusal(const std::vector<std::string>& files) const {
    if (install_page() || uninstalled_) return "Install JAGE Hub first";
    if (box_open_ || feed_dialog_open_ || path_open_ || quit_asked_ || platforms_.licence_open || !dialog_commit_.empty()) return "Close the open dialog first";
    if (files.size() != 1) return "One engine file at a time";
    if (files.front().ends_with(kEngineFile)) return {};
    return "JAGE Hub takes engine files, .jageexport";
}

void HubApp::wire_paths() {
    ui::Document& doc = document();
    if (ui::Element* e = doc.find("path-ok")) e->on_click = [this](ui::Element&) { use_typed_path(); };
    if (ui::Element* e = doc.find("path-cancel")) e->on_click = [this](ui::Element&) { close_path_dialog(); };
    if (ui::Element* e = doc.find("path-field")) {
        e->on_confirm = [this](ui::Element&) { use_typed_path(); };
        // a text field keeps Escape for itself, and here one press leaves the dialog
        e->on_key = [this](ui::Element&, ui::KeyboardEvent& k) {
            if (!k.down || k.key != ui::Key::Escape) return;
            k.prevented = k.stopped = true;
            close_path_dialog();
        };
    }
    ui::Element* root = doc.find("hub");
    if (root == nullptr) return;
    root->on_drag_over = [this](ui::Element&, ui::DragEvent& e) {
        if (e.data.type != "files") return;
        e.verb = drop_refusal(e.data.items);
        e.refused = !e.verb.empty();
        e.accepted = !e.refused;
        if (e.accepted) e.verb = "Install this engine";
    };
    root->on_drop = [this](ui::Element&, ui::DragEvent& e) {
        if (e.data.type != "files" || !drop_refusal(e.data.items).empty()) return;
        show_page("engines");
        install_engine_from(e.data.items.front());
    };
}

}  // namespace jage::hub
