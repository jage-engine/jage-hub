// The Packages page of the window: a project's packages through its engine's `jage package`, never its files.
#include <algorithm>
#include <cstdio>
#include <memory>
#include <string>
#include <utility>

#include "app/elements.hpp"
#include "app/hub_app.hpp"
#include "jage/core/diagnostics.hpp"
#include "jage/platform/file.hpp"
#include "jage/ui/document.hpp"

namespace jage::hub {

namespace {

namespace j = core::json;

std::string kib(std::int64_t bytes) {
    char text[32];
    if (bytes >= 1024 * 1024) std::snprintf(text, sizeof text, "%.1f MiB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    else std::snprintf(text, sizeof text, "%.1f KiB", static_cast<double>(bytes) / 1024.0);
    return text;
}

// A dropdown's choice: its commas would split the choices.
std::string choice_text(std::string_view text) {
    std::string out = clean_line(text, 120);
    std::replace(out.begin(), out.end(), ',', ' ');
    return out;
}

std::string joined(const std::vector<std::string>& lines, std::string_view separator) {
    std::string out;
    for (const std::string& l : lines) {
        if (!out.empty()) out += separator;
        out += l;
    }
    return out;
}

const PackageInfo* info_of(const PackagesView& v, std::string_view name) {
    for (const auto& [n, info] : v.info)
        if (n == name) return &info;
    return nullptr;
}

const PackageRow* row_named(const PackageList& list, std::string_view name) {
    for (const PackageRow& r : list.packages)
        if (r.name == name) return &r;
    return nullptr;
}

std::vector<std::string> key_paths(const PackagesView& v) {
    std::vector<std::string> out;
    for (const auto& [cls, path] : v.key_files) out.push_back(path);
    return out;
}

std::string text_of(const std::vector<std::pair<std::string, std::string>>& pairs, std::string_view key) {
    for (const auto& [k, value] : pairs)
        if (k == key) return value;
    return {};
}

void set_pair(std::vector<std::pair<std::string, std::string>>& pairs, const std::string& key, std::string value) {
    std::erase_if(pairs, [&](const auto& k) { return k.first == key; });
    pairs.emplace_back(key, std::move(value));
}

// The version choice of the selected package: its locked version first, then the newer candidates, newest first.
std::vector<std::string> choices_of(const PackagesView& v) {
    const PackageInfo* info = info_of(v, v.selected);
    const PackageRow* row = row_named(v.list, v.selected);
    if (info == nullptr || row == nullptr || !row->direct || row->source != "feed") return {};
    return version_choices(*info, row->version);
}

}  // namespace

void HubApp::wire_packages() {
    ui::Document& doc = document();
    if (ui::Element* e = doc.find("packages-project")) {
        e->on_change = [this](ui::Element& dropdown) {
            if (dropdown.selected_index() >= packages_.folders.size() || packages_.folders[dropdown.selected_index()] == packages_.folder) return;
            packages_project_ = packages_.folders[dropdown.selected_index()];
            packages_.dirty = true;
        };
    }
    if (ui::Element* e = doc.find("packages-refresh")) {
        e->on_click = [this](ui::Element&) {
            refresh_projects();
            packages_.dirty = true;
        };
    }
    if (ui::Element* e = doc.find("packages-search")) {
        e->on_text_changed = [this](ui::Element& field) { packages_.search_text = field.text(); };
        e->on_navigation = [this](ui::Element&, ui::NavigationEvent& ev) {
            if (ev.kind != ui::NavigationEvent::Kind::Submit) return;
            check_package_feeds();
            ev.prevented = ev.stopped = true;
        };
    }
    if (ui::Element* e = doc.find("packages-check")) e->on_click = [this](ui::Element&) { check_package_feeds(); };
    if (ui::Element* e = doc.find("packages-read-cancel")) e->on_click = [this](ui::Element&) { cancel_feed_reads(); };
    if (ui::Element* e = doc.find("packages-update-all")) e->on_click = [this](ui::Element&) { ask_update_all(); };
    if (ui::Element* e = doc.find("packages-store-remove")) e->on_click = [this](ui::Element&) { sweep_store(); };
    if (ui::Element* e = doc.find("packages-banner-action")) {
        e->on_click = [this](ui::Element&) {
            const Banner b = package_banner(packages_.list);
            Params p;
            p.project = packages_.folder;
            p.key_files = key_paths(packages_);
            if (b.action == "resolve") start_package_op("package.resolve", std::move(p), "Resolve the packages");
            else if (b.action == "restore") start_package_op("package.restore", std::move(p), "Restore the packages");
        };
    }
    if (ui::Element* e = doc.find("package-detail-versions")) {
        e->on_change = [this](ui::Element& dropdown) {
            packages_.version_choice = dropdown.selected_index();
            packages_.rebuild = true;
        };
    }
    if (ui::Element* e = doc.find("package-detail-update")) {
        e->on_click = [this](ui::Element&) {
            const std::vector<std::string> choices = choices_of(packages_);
            if (packages_.version_choice == 0 || packages_.version_choice >= choices.size()) return;
            Params p;
            p.project = packages_.folder;
            p.names = {packages_.selected};
            p.to = choices[packages_.version_choice];
            p.key_files = key_paths(packages_);
            std::string title = "Update " + packages_.selected + " to " + p.to;
            start_package_op("package.update", std::move(p), std::move(title));
        };
    }
}

void HubApp::package_line(std::string_view text, bool error) {
    packages_.line = clean_line(text, 2000);
    packages_.line_error = error;
    set_line("packages-line", packages_.line, error);
}

bool HubApp::package_changing() const { return packages_.op != 0 || packages_.writing || packages_.sweeping; }

void HubApp::reset_package_view(const std::string& folder) {
    cancel_feed_reads();
    packages_.folder = folder;
    packages_.engine = PackageEngine{};
    packages_.listed = packages_.stored = false;
    packages_.list = PackageList{};
    packages_.store = PackageStore{};
    packages_.list_error.clear();
    packages_.store_error.clear();
    packages_.search = PackageSearch{};
    packages_.searched = packages_.searching = packages_.search_again = false;
    packages_.search_error.clear();
    packages_.selected.clear();
    packages_.info.clear();
    packages_.info_loading.clear();
    packages_.info_error.clear();
    packages_.version_choice = 0;
    packages_.result_notes.clear();
    package_line("", false);
}

void HubApp::refresh_packages() {
    packages_.dirty = false;
    // a project chosen in the dropdown: nothing of the one shown before stays, and no control acts on it
    if (!packages_project_.empty() && packages_project_ != packages_.folder) reset_package_view(packages_project_);
    packages_.info.clear();
    packages_.info_loading.clear();
    packages_.info_error.clear();
    const std::uint64_t generation = ++packages_.generation;
    packages_.reading = true;
    // the result of a change stays on the line while the list is read again
    if (packages_.line.empty()) package_line("Reading the packages", false);
    build_packages();
    struct Read {
        std::vector<std::string> folders;
        std::string folder;
        PackageEngine engine;
        Answer list, store;
    };
    auto read = std::make_shared<Read>();
    std::vector<std::string> listed;
    for (const ProjectEntry& p : projects_) listed.push_back(p.folder);
    background_.run(
        [read, state = options_.state, home = options_.home, listed, wanted = packages_project_, selected = selected_] {
            for (const std::string& f : listed)
                if (platform::is_directory(f)) read->folders.push_back(f);
            const auto there = [&](const std::string& f) { return !f.empty() && std::find(read->folders.begin(), read->folders.end(), f) != read->folders.end(); };
            read->folder = there(wanted) ? wanted : there(selected) ? selected : read->folders.empty() ? std::string() : read->folders.front();
            if (read->folder.empty()) return;
            read->engine = package_engine(state, home, read->folder);
            if (!read->engine.ok) return;
            const EngineClient client = *read->engine.client;
            Params p;
            p.project = read->folder;
            read->list = client.query("package.list", p);
            if (package_gate(client, "package.cache").empty()) read->store = client.query("package.cache", Params{});
            else read->store.failure = Failure::Closed;
        },
        [this, read, generation] {
            if (generation != packages_.generation) return;
            packages_.folders = read->folders;
            if (read->folder != packages_.folder) reset_package_view(read->folder);
            packages_.reading = false;
            if (read->folder.empty()) {
                package_line(projects_.empty() ? "No project yet: New project makes one, Open on the Projects page adds a folder." : "No listed project folder is there.", false);
                build_packages();
                return;
            }
            packages_.engine = read->engine;
            packages_.listed = read->engine.ok && read->list.ok();
            packages_.list = packages_.listed ? read_package_list(read->list.value) : PackageList{};
            packages_.list_error = read->engine.ok ? read->list.sentence : std::string();
            packages_.stored = read->engine.ok && read->store.ok();
            packages_.store = packages_.stored ? read_package_store(read->store.value) : PackageStore{};
            packages_.store_error = read->store.failure == Failure::Closed ? std::string() : read->store.sentence;
            if (!read->engine.ok) package_line(read->engine.refusal, false);
            else if (!read->list.ok()) package_line(read->list.sentence, true);
            else if (packages_.line.starts_with("Reading the packages")) package_line("", false);
            build_packages();
            if (!packages_.selected.empty()) select_package(packages_.selected);
        });
}

void HubApp::build_packages() {
    packages_.rebuild = false;
    ui::Document& doc = document();
    PackagesView& v = packages_;
    const bool engine_ok = v.engine.ok && v.engine.client != nullptr;
    // no change starts while one runs or while the list of the shown project is read
    const bool changing = package_changing() || v.reading;
    const bool feed_reading = v.searching || !v.info_loading.empty() || v.outdated_reading;
    const auto closed = [&](std::string_view feature) { return engine_ok ? package_gate(*v.engine.client, feature) : std::string("no engine"); };
    std::vector<std::string> closed_lines;
    const auto note_closed = [&](std::string_view control, const std::string& why) {
        if (engine_ok && !why.empty()) closed_lines.push_back(std::string(control) + ": " + why);
    };
    if (ui::Element* e = doc.find("packages-project")) {
        std::string choices;
        std::size_t at = 0;
        for (std::size_t i = 0; i < v.folders.size(); ++i) {
            const ProjectEntry* p = find_project(projects_, v.folders[i]);
            if (!choices.empty()) choices += ",";
            choices += choice_text(p != nullptr && !p->name.empty() ? p->name : std::string(platform::file_name(v.folders[i])));
            if (v.folders[i] == v.folder) at = i;
        }
        e->set_attribute("choices", choices);
        e->set_selected_index(at);
        e->set_enabled(!v.folders.empty());
    }
    std::string engine_line;
    if (engine_ok) engine_line = "Engine " + engine_text(v.engine.engine) + ", " + clean_line(v.folder, 2000);
    if (ui::Element* e = doc.find("packages-engine")) e->set_text(engine_line);
    if (ui::Element* e = doc.find("packages-body")) e->toggle_class("hidden", !engine_ok);
    // a feed read names itself and can be ended
    std::string reading;
    if (v.searching) reading = "Reading the feeds for Check feeds";
    else if (!v.info_loading.empty()) reading = "Reading the feeds for the detail of " + v.info_loading;
    else if (v.outdated_reading) reading = "Reading the feeds for Update all";
    if (ui::Element* e = doc.find("packages-reading")) e->toggle_class("hidden", !feed_reading);
    if (ui::Element* e = doc.find("packages-reading-text")) e->set_text(clean_line(reading, 400));
    // the notes of the list and of the last change
    if (ui::Element* notes = doc.find("packages-notes")) {
        notes->clear_children();
        std::vector<std::string> all = v.result_notes;
        for (const std::string& n : v.list.notes)
            if (std::find(all.begin(), all.end(), n) == all.end()) all.push_back(n);
        for (std::size_t i = 0; i < all.size(); ++i) add_child(*notes, "Label", "packages-note-" + std::to_string(i), "hub-detail", clean_line(all[i], 2000));
    }
    // the banner and the list
    const Banner banner = v.listed ? package_banner(v.list) : Banner{};
    const std::string banner_closed = banner.action.empty() ? std::string() : closed("package." + banner.action);
    note_closed(banner.action == "resolve" ? "Resolve" : "Restore", banner_closed);
    if (ui::Element* e = doc.find("packages-banner")) e->toggle_class("hidden", banner.action.empty());
    if (ui::Element* e = doc.find("packages-banner-text")) e->set_text(clean_line(banner.text, 2000));
    if (ui::Element* e = doc.find("packages-banner-action")) {
        e->set_text(banner.action == "restore" ? "Restore" : "Resolve");
        e->set_enabled(banner_closed.empty() && !changing);
    }
    const std::string update_closed = closed("package.update"), remove_closed = closed("package.remove");
    std::string update_all_closed = update_closed.empty() ? closed("package.outdated") : update_closed;
    note_closed("Update", update_closed);
    note_closed("Remove", remove_closed);
    if (update_closed.empty()) note_closed("Update all", update_all_closed);
    if (ui::Element* e = doc.find("packages-update-all")) e->set_enabled(update_all_closed.empty() && v.listed && !changing && !v.outdated_reading);
    if (ui::Element* list = doc.find("packages-rows")) {
        list->clear_children();
        const std::vector<ShownRow> shown = v.listed ? package_tree(v.list) : std::vector<ShownRow>{};
        for (std::size_t k = 0; k < shown.size(); ++k) {
            const PackageRow& r = v.list.packages[shown[k].index];
            const std::string n = std::to_string(k);
            ui::Element& row = add_child(*list, "VisualElement", "package-row-" + n, shown[k].depth > 0 ? "hub-package-row hub-package-nested" : "hub-package-row", {});
            ui::Element& main = add_child(row, "Button", "package-" + n, r.name == v.selected ? "hub-package-main selected" : "hub-package-main", {});
            add_child(main, "Label", "package-name-" + n, "hub-package-name", r.display_name.empty() || r.display_name == r.name ? r.name : r.display_name + " (" + r.name + ")");
            add_child(main, "Label", "package-version-" + n, "hub-package-cell", r.version);
            if (!r.source.empty()) add_child(main, "Label", "package-source-" + n, "hub-badge", r.source);
            if (signing_warns(r.signing)) add_child(main, "Label", "package-signing-" + n, "hub-badge hub-badge-warning", r.signing);
            const std::string state = r.state == "linked" && !r.linked_version.empty() ? "linked " + r.linked_version : r.state;
            add_child(main, "Label", "package-state-" + n, r.state == "ok" ? "hub-package-cell" : "hub-package-cell hub-package-attention", state);
            if (const std::string where = shown_location(r.source, r.location); !where.empty()) add_child(main, "Label", "package-location-" + n, "hub-package-cell", where);
            const std::string name = r.name;
            main.on_click = [this, name](ui::Element&) { select_package(name); };
            if (!r.direct) continue;
            ui::Element& update = add_child(row, "Button", "package-update-" + n, "hub-button", "Update");
            // update takes newer versions of feed packages and fetches a git package's rev again
            update.set_enabled(update_closed.empty() && !changing && (r.source == "feed" || r.source == "git"));
            update.on_click = [this, name](ui::Element&) {
                Params p;
                p.project = packages_.folder;
                p.names = {name};
                p.key_files = key_paths(packages_);
                start_package_op("package.update", std::move(p), "Update " + name);
            };
            ui::Element& remove = add_child(row, "Button", "package-remove-" + n, "hub-button", "Remove");
            remove.set_enabled(remove_closed.empty() && !changing);
            remove.on_click = [this, name](ui::Element&) {
                Params p;
                p.project = packages_.folder;
                p.name = name;
                run_package_write("package.remove", {std::move(p)}, "Remove " + name);
            };
        }
        if (v.listed && shown.empty()) add_child(*list, "Label", "packages-empty", "hub-detail", "The project uses no package yet: Check feeds lists what the feeds offer.");
    }
    // the detail of the selected package
    const PackageInfo* info = info_of(v, v.selected);
    if (ui::Element* e = doc.find("packages-detail")) e->toggle_class("hidden", v.selected.empty());
    if (ui::Element* e = doc.find("package-detail-title")) e->set_text(v.selected);
    std::string detail;
    if (info != nullptr) {
        detail = info->description.empty() ? std::string("No description.") : info->description;
        if (!info->licence.empty()) detail += " Licence " + info->licence + ".";
        if (info->bytes > 0) detail += " " + kib(info->bytes) + ".";
        if (!info->admits_engine) detail += " This engine is not admitted: " + info->reason;
    } else if (!v.info_loading.empty()) {
        detail = "Reading package.info of " + v.selected;
    } else {
        detail = v.info_error;
    }
    if (ui::Element* e = doc.find("package-detail-text")) e->set_text(clean_line(detail, 2000));
    const std::vector<std::string> choices = choices_of(v);
    const bool versions = !choices.empty();
    if (v.version_choice >= choices.size()) v.version_choice = 0;
    if (ui::Element* e = doc.find("package-detail-versions")) {
        std::string text;
        for (std::size_t i = 0; i < choices.size(); ++i) {
            if (!text.empty()) text += ",";
            text += choice_text(choices[i] + (i == 0 ? " (locked)" : ""));
        }
        e->set_attribute("choices", text);
        e->set_selected_index(v.version_choice);
        e->toggle_class("hidden", !versions);
    }
    if (ui::Element* e = doc.find("package-detail-update")) {
        e->toggle_class("hidden", !versions);
        e->set_enabled(versions && v.version_choice > 0 && update_closed.empty() && !changing);
        if (versions) e->set_text("Update to " + choices[v.version_choice]);
    }
    // the feeds
    const std::string search_closed = closed("package.search"), add_closed = engine_ok ? add_by_name_gate(*v.engine.client) : std::string("no engine");
    note_closed("Check feeds", search_closed);
    if (search_closed.empty()) note_closed("Add", engine_ok ? add_closed : std::string());
    if (ui::Element* e = doc.find("packages-check")) e->set_enabled(search_closed.empty() && !v.searching && engine_ok);
    if (ui::Element* feeds = doc.find("packages-feeds")) {
        feeds->clear_children();
        std::size_t k = 0;
        if (v.searching) add_child(*feeds, "Label", "packages-feeds-reading", "hub-detail", "Reading the feeds");
        else if (!v.search_error.empty()) add_child(*feeds, "Label", "packages-feeds-error", "hub-detail hub-line-error", v.search_error);
        else if (!v.searched) add_child(*feeds, "Label", "packages-feeds-hint", "hub-detail", "Check feeds lists the packages the project's feeds offer for its engine.");
        std::vector<std::string> told;
        for (const FeedReach& f : v.search.feeds)
            if (!f.reachable) {
                add_child(*feeds, "Label", "packages-feed-" + std::to_string(k++), "hub-detail hub-line-error",
                          "Not reached: " + shown_location({}, f.location) + (f.why.empty() ? std::string() : " (" + f.why + ")"));
                told.push_back(f.why);
            }
        std::size_t m = 0;
        for (const std::string& n : v.search.notes)
            if (std::find(told.begin(), told.end(), n) == told.end()) add_child(*feeds, "Label", "packages-feed-note-" + std::to_string(m++), "hub-detail", n);
        for (std::size_t i = 0; i < v.search.needs_key.size(); ++i) {
            const std::string n = std::to_string(i), cls = v.search.needs_key[i];
            ui::Element& row = add_child(*feeds, "VisualElement", "key-row-" + n, "hub-key-row", {});
            add_child(row, "Label", "key-class-" + n, "hub-detail hub-grow", "The class " + cls + " needs its key file");
            ui::Element& field = add_child(row, "TextField", "key-file-" + n, "hub-search", {});
            const std::string draft = text_of(v.key_drafts, cls);
            field.set_text(!draft.empty() ? draft : text_of(v.key_files, cls));
            field.on_text_changed = [this, cls](ui::Element& f) { set_pair(packages_.key_drafts, cls, std::string(f.text())); };
            add_child(row, "Button", "key-use-" + n, "hub-button", "Use key file").on_click = [this, i](ui::Element&) { use_key_file(i); };
        }
    }
    if (ui::Element* list = doc.find("packages-available")) {
        list->clear_children();
        for (std::size_t i = 0; i < v.search.packages.size(); ++i) {
            const SearchRow& r = v.search.packages[i];
            const std::string n = std::to_string(i), name = r.name;
            ui::Element& row = add_child(*list, "VisualElement", "available-row-" + n, "hub-package-row", {});
            ui::Element& main = add_child(row, "Button", "available-" + n, r.name == v.selected ? "hub-package-main selected" : "hub-package-main", {});
            add_child(main, "Label", "available-name-" + n, "hub-package-name", r.display_name.empty() || r.display_name == r.name ? r.name : r.display_name + " (" + r.name + ")");
            add_child(main, "Label", "available-version-" + n, "hub-package-cell", r.candidate.empty() ? std::string("no version for this engine") : r.candidate);
            if (!r.cls.empty() && r.cls != "public") add_child(main, "Label", "available-class-" + n, "hub-badge", r.cls);
            const bool used = row_named(v.list, r.name) != nullptr;
            const std::string state = search_state(r, used);
            add_child(main, "Label", "available-state-" + n,
                      used || r.state == "available" || r.state == "installed" ? "hub-package-cell" : "hub-package-cell hub-package-attention", state);
            main.on_click = [this, name](ui::Element&) { select_package(name); };
            if (!offers_add(r, used)) continue;
            ui::Element& add = add_child(row, "Button", "available-add-" + n, "hub-button", "Add");
            add.set_enabled(add_closed.empty() && !changing);
            add.on_click = [this, name](ui::Element&) {
                Params p;
                p.project = packages_.folder;
                p.name = name;
                p.key_files = key_paths(packages_);
                start_package_op("package.add", std::move(p), "Add " + name);
            };
        }
        if (v.searched && v.search.packages.empty() && v.search_error.empty())
            add_child(*list, "Label", "available-none", "hub-detail", v.searched_text.empty() ? "The feeds offer no package." : "No package matches " + clean_line(v.searched_text, 200) + ".");
    }
    // the store, which every project of this user shares
    const std::string cache_closed = closed("package.cache");
    note_closed("Storage", cache_closed);
    std::string storage;
    if (v.stored)
        storage = std::to_string(v.store.entries.size()) + (v.store.entries.size() == 1 ? " package, " : " packages, ") + kib(v.store.bytes) + " in " + v.store.store;
    else if (!v.store_error.empty())
        storage = v.store_error;
    if (ui::Element* e = doc.find("packages-storage")) e->set_text(clean_line(storage, 2000));
    if (ui::Element* e = doc.find("packages-store-remove")) {
        e->toggle_class("hidden", !v.stored);
        e->set_enabled(v.stored && cache_closed.empty() && closed("package.list").empty() && !changing);
    }
    set_line("packages-closed", closed_lines.empty() ? std::string() : "Not offered by this engine: " + joined(closed_lines, "; "), false);
    main_window().dirty = true;
}

void HubApp::select_package(const std::string& name) {
    if (name != packages_.selected) packages_.version_choice = 0;
    packages_.selected = name;
    packages_.info_error.clear();
    packages_.rebuild = true;
    if (info_of(packages_, name) != nullptr || packages_.info_loading == name || !packages_.engine.ok) return;
    if (const std::string why = package_gate(*packages_.engine.client, "package.info.name"); !why.empty()) {
        packages_.info_error = "The detail needs package.info: " + why;
        return;
    }
    packages_.info_loading = name;
    auto answer = std::make_shared<Answer>();
    const std::uint64_t generation = packages_.generation;
    Params p;
    p.project = packages_.folder;
    p.name = name;
    p.key_files = key_paths(packages_);
    background_.run([answer, client = *packages_.engine.client, p, stop = packages_.feed_stop] { *answer = client.query("package.info.name", p, stop.get()); },
                    [this, answer, generation, name] {
                        if (generation != packages_.generation || packages_.info_loading != name) return;
                        packages_.info_loading.clear();
                        if (answer->ok()) packages_.info.emplace_back(name, read_package_info(answer->value));
                        else packages_.info_error = answer->failure == Failure::Cancelled ? "Reading the detail was cancelled." : answer->sentence;
                        packages_.rebuild = true;
                    });
}

void HubApp::check_package_feeds() {
    if (!packages_.engine.ok || packages_.searching || !package_gate(*packages_.engine.client, "package.search").empty()) return;
    packages_.searching = true;
    packages_.search_error.clear();
    packages_.searched_text = packages_.search_text;
    packages_.rebuild = true;
    auto answer = std::make_shared<Answer>();
    Params p;
    p.project = packages_.folder;
    p.text = packages_.search_text;
    p.key_files = key_paths(packages_);
    const std::string folder = packages_.folder;
    background_.run([answer, client = *packages_.engine.client, p, stop = packages_.feed_stop] { *answer = client.query("package.search", p, stop.get()); },
                    [this, answer, folder] {
                        if (folder != packages_.folder) return;
                        packages_.searching = false;
                        packages_.searched = true;
                        packages_.search = answer->ok() ? read_package_search(answer->value) : PackageSearch{};
                        packages_.search_error = answer->ok() ? std::string() : answer->failure == Failure::Cancelled ? "Check feeds was cancelled." : answer->sentence;
                        packages_.rebuild = true;
                        // a key file given while the feeds were read takes part in the next read
                        if (packages_.search_again) {
                            packages_.search_again = false;
                            check_package_feeds();
                        }
                    });
}

void HubApp::cancel_feed_reads() {
    packages_.feed_stop->store(true);
    packages_.feed_stop = std::make_shared<std::atomic<bool>>(false);
}

void HubApp::use_key_file(std::size_t row) {
    if (row >= packages_.search.needs_key.size()) return;
    const std::string cls = packages_.search.needs_key[row];
    const ui::Element* field = document().find("key-file-" + std::to_string(row));
    const std::string path = field != nullptr ? std::string(field->text()) : std::string();
    auto result = std::make_shared<std::pair<bool, std::string>>();
    // the key file is read off the window's thread, as every other read
    background_.run([result, path, cls] { result->first = check_key_file(path, cls, result->second); },
                    [this, result, path, cls] {
                        if (!result->first) {
                            package_line(result->second, true);
                            return;
                        }
                        set_pair(packages_.key_files, cls, path);
                        packages_.info.clear();
                        package_line("The key file of the class " + cls + " is used for this window's package reads and changes.", false);
                        if (packages_.searching) packages_.search_again = true;
                        else check_package_feeds();
                    });
}

void HubApp::start_package_op(std::string_view feature, Params p, std::string title) {
    if (!packages_.engine.ok || package_changing()) return;
    std::string why;
    const std::shared_ptr<EngineClient> client = packages_.engine.client;
    const std::uint64_t id = client->start(ops_, feature, p, title, why);
    if (id == 0) {
        package_line(why, true);
        return;
    }
    packages_.op = id;
    packages_.result_notes.clear();
    package_line("", false);
    packages_.rebuild = true;
    watched_.push_back(Watched{id, [this, client, f = std::string(feature), title](const platform::OperationState& st) {
                                   packages_.op = 0;
                                   const Answer a = client->finished(f, st);
                                   if (a.failure == Failure::Cancelled) {
                                       package_line(title + " was cancelled: the list shows what the project holds now.", false);
                                   } else if (!a.ok()) {
                                       package_line(a.sentence.empty() ? title + " failed: hub.log says why." : a.sentence, true);
                                   } else {
                                       const j::Value* result = a.value.find("result");
                                       const PackageList changed = result != nullptr ? read_package_list(*result) : PackageList{};
                                       packages_.result_notes = changed.notes;
                                       package_line(title + ": " + (changed.changed.empty() ? std::string("nothing changed.") : joined(changed.changed, ", ") + "."), false);
                                   }
                                   // the list and the store follow every change, as the engine left them
                                   packages_.dirty = true;
                               }});
    build_status();
}

void HubApp::run_package_write(std::string_view feature, std::vector<Params> calls, std::string what) {
    if (!packages_.engine.ok || package_changing() || calls.empty()) return;
    if (const std::string why = package_gate(*packages_.engine.client, feature); !why.empty()) {
        package_line(why, true);
        return;
    }
    packages_.writing = true;
    packages_.write_title = what;
    packages_.result_notes.clear();
    package_line(what + ": running", false);
    packages_.rebuild = true;
    struct Run {
        std::vector<Answer> answers;
    };
    auto run = std::make_shared<Run>();
    // a write has the fix limit and no Cancel: it is never ended in the middle of the project's or the store's files
    background_.run(
        [run, client = *packages_.engine.client, calls = std::move(calls), f = std::string(feature)] {
            for (const Params& p : calls) {
                run->answers.push_back(client.query(f, p));
                if (!run->answers.back().ok()) return;
            }
        },
        [this, run, what, f = std::string(feature)] {
            packages_.writing = false;
            packages_.write_title.clear();
            const Answer* failed = nullptr;
            for (const Answer& a : run->answers)
                if (!a.ok()) failed = &a;
            if (failed != nullptr) {
                package_line(what + ": " + failed->sentence, true);
            } else if (f == "package.remove" && !run->answers.empty()) {
                const PackageList changed = read_package_list(run->answers.back().value);
                packages_.result_notes = changed.notes;
                package_line(what + ": done" + (changed.changed.empty() ? std::string(".") : ", " + joined(changed.changed, ", ") + "."), false);
            } else {
                package_line(what + ": done.", false);
            }
            packages_.dirty = true;
            if (quit_asked_) show_quit_dialog(operation_running());
        });
}

void HubApp::sweep_store() {
    if (!packages_.engine.ok || package_changing() || !packages_.stored) return;
    packages_.sweeping = true;
    package_line("Asking the engine of each listed project which packages it uses", false);
    packages_.rebuild = true;
    struct Sweep {
        Answer store;
        std::vector<ProjectUse> uses;
    };
    auto sweep = std::make_shared<Sweep>();
    std::vector<std::string> listed;
    for (const ProjectEntry& p : projects_) listed.push_back(p.folder);
    // every listed project, through its own engine's package.list; one that cannot answer keeps every entry
    background_.run(
        [sweep, client = *packages_.engine.client, listed, state = options_.state, home = options_.home] {
            for (const std::string& folder : listed) {
                ProjectUse u;
                u.folder = folder;
                const PackageEngine pe = package_engine(state, home, folder);
                if (!pe.ok) {
                    u.why = pe.refusal;
                    sweep->uses.push_back(std::move(u));
                    continue;
                }
                Params p;
                p.project = folder;
                const Answer a = pe.client->query("package.list", p);
                if (!a.ok()) {
                    u.why = a.sentence;
                    sweep->uses.push_back(std::move(u));
                    continue;
                }
                sweep->uses.push_back(project_use(folder, read_package_list(a.value)));
            }
            sweep->store = client.query("package.cache", Params{});
        },
        [this, sweep] {
            packages_.sweeping = false;
            packages_.rebuild = true;
            if (!sweep->store.ok()) {
                package_line(sweep->store.sentence, true);
                return;
            }
            const PackageStore store = read_package_store(sweep->store.value);
            const StoreSweep found = unused_entries(store, sweep->uses);
            if (!found.unasked.empty()) {
                package_line("", false);
                show_box("Nothing is removed: these listed projects could not say which packages they use, so they keep every one.", found.unasked, "OK", false, {});
                return;
            }
            if (found.remove.empty()) {
                package_line("Every package in the store is used by a listed project.", false);
                return;
            }
            package_line("", false);
            std::vector<std::string> lines;
            std::vector<Params> calls;
            for (const StoreEntry& e : found.remove) {
                lines.push_back(e.name + " " + e.version + ", " + kib(e.bytes));
                Params p;
                p.name = e.name;
                p.version = e.version;
                calls.push_back(std::move(p));
            }
            const std::string what = found.remove.size() == 1 ? "Remove 1 package from the store" : "Remove " + std::to_string(found.remove.size()) + " packages from the store";
            show_box("No listed project uses these packages. Remove them from the store?", lines, "Remove", true,
                     [this, calls, what] { run_package_write("package.cache", calls, what); });
        });
}

void HubApp::ask_update_all() {
    if (!packages_.engine.ok || package_changing() || packages_.outdated_reading) return;
    if (const std::string why = package_gate(*packages_.engine.client, "package.outdated"); !why.empty()) return;
    packages_.outdated_reading = true;
    package_line("Reading what Update all changes", false);
    packages_.rebuild = true;
    auto answer = std::make_shared<Answer>();
    const std::uint64_t generation = packages_.generation;
    Params p;
    p.project = packages_.folder;
    p.key_files = key_paths(packages_);
    background_.run([answer, client = *packages_.engine.client, p, stop = packages_.feed_stop] { *answer = client.query("package.outdated", p, stop.get()); },
                    [this, answer, generation] {
                        packages_.outdated_reading = false;
                        packages_.rebuild = true;
                        if (generation != packages_.generation) return;
                        if (answer->failure == Failure::Cancelled) {
                            package_line("Reading what Update all changes was cancelled.", false);
                            return;
                        }
                        if (!answer->ok()) {
                            package_line(answer->sentence, true);
                            return;
                        }
                        const Outdated outdated = read_outdated(answer->value);
                        const std::vector<std::string> changes = update_all_changes(outdated, packages_.list);
                        const bool unreached = feed_unreached(outdated.notes);
                        packages_.result_notes = outdated.notes;
                        if (changes.empty()) {
                            package_line(unreached ? "Not every feed was reached, so Update all cannot say the packages are at the newest version: the notes say which."
                                                   : "Every package is at the version the feeds offer for this engine.",
                                         unreached);
                            return;
                        }
                        if (package_changing()) {
                            package_line("A package change started meanwhile: Update all asks again once it has ended.", false);
                            return;
                        }
                        package_line("", false);
                        const std::string text = unreached ? "Not every feed was reached (the notes say which). Update all changes:" : "Update all changes:";
                        show_box(text, changes, "Update all", true, [this] {
                            Params all;
                            all.project = packages_.folder;
                            all.key_files = key_paths(packages_);
                            start_package_op("package.update", std::move(all), "Update all packages");
                        });
                    });
}

}  // namespace jage::hub
