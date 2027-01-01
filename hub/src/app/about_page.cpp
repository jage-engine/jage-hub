// The About page: the Hub's version, commit and pinned engine, the contract range, the trusted Hub keys.
#include <string>
#include <vector>

#include "app/elements.hpp"
#include "app/hub_app.hpp"
#include "engine_client.hpp"
#include "first_install.hpp"
#include "jage/build/hub_package.hpp"
#include "jage/platform/file.hpp"

namespace jage::hub {

void HubApp::refresh_about() {
    ui::Document& doc = document();
    const Identity& id = options_.identity;
    if (ui::Element* e = doc.find("about-version")) e->set_text("JAGE Hub " + id.version);
    if (ui::Element* e = doc.find("about-editor-log")) e->set_text("Editor log: " + id.editor_log);
    if (ui::Element* e = doc.find("about-hub-log")) e->set_text("JAGE Hub log: " + id.hub_log);
    if (ui::Element* e = doc.find("about-commit")) e->set_text("Commit " + id.commit);
    if (ui::Element* e = doc.find("about-engine")) e->set_text("Built on JAGE engine " + id.engine_version + ", commit " + id.engine_commit);
    if (ui::Element* e = doc.find("about-contract")) {
        e->set_text(kContractMin == kContractMax ? "Speaks the engine contract " + std::to_string(kContractMin)
                                                 : "Speaks the engine contracts " + std::to_string(kContractMin) + " to " + std::to_string(kContractMax));
    }
    const std::vector<build::HubKey>& keys = id.keys;
    bool development = false;
    if (ui::Element* list = doc.find("about-keys")) {
        list->clear_children();
        for (std::size_t i = 0; i < keys.size(); ++i) {
            development = development || development_hub_key(keys[i]);
            add_child(*list, "Label", "about-key-" + std::to_string(i), "hub-detail", keys[i].id + (development_hub_key(keys[i]) ? ", the development key" : ""));
        }
        if (keys.empty()) add_child(*list, "Label", "about-key-none", "hub-detail", "None: this build takes no JAGE Hub package.");
    }
    set_line("about-development", development ? "This build trusts the development key: packages are checked for damage, not for origin." : "", false);
    set_line("about-build-folder", id.build_folder ? "This JAGE Hub runs from a build folder." : "", false);
    show_menu_entry();
    build_hub_versions();
}

void HubApp::show_menu_entry() {
    ui::Element* panel = document().find("about-menu");
    if (panel == nullptr) return;
    panel->toggle_class("hidden", !options_.menu_entry);
    if (!options_.menu_entry) return;
    const bool written = menu_entry_written(options_.home);
    set_line("about-menu-line", written ? "JAGE Hub is in your applications menu. Remove it here before you delete the folder JAGE Hub runs from."
                                        : "JAGE Hub starts from its folder. An entry in your applications menu is made only when you press this.", false);
    if (ui::Element* e = document().find("about-menu-change")) e->set_text(written ? "Remove from the applications menu" : "Add to the applications menu");
}

void HubApp::change_menu_entry() {
    std::string error;
    const bool ok = menu_entry_written(options_.home) ? remove_menu_entry(options_.home, options_.roots, error)
                                                      : write_menu_entry(options_.home, options_.roots, platform::executable_path(), error);
    show_menu_entry();
    if (!ok) set_line("about-menu-line", error, true);
    main_window().dirty = true;
}

}  // namespace jage::hub
