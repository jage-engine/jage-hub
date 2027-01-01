// The Platforms page: a card per platform with its status, purpose and action, its tools, findings and devices behind the details.
#include <algorithm>
#include <atomic>
#include <cctype>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "app/elements.hpp"
#include "app/hub_app.hpp"
#include "app/look.hpp"
#include "jage/build/feed.hpp"
#include "jage/core/diagnostics.hpp"
#include "jage/platform/process.hpp"
#include "jage/platform/time.hpp"
#include "state.hpp"

namespace jage::hub {

namespace {

namespace j = core::json;


std::string severity_word(std::string_view s) {
    if (s == "error") return "Error";
    if (s == "warning") return "Warning";
    if (s == "ok") return "Ok";
    return std::string(s);
}

const PlatformRow* row_of(const PlatformsView& v, std::string_view platform) {
    for (const PlatformRow& r : v.rows)
        if (r.platform == platform) return &r;
    return nullptr;
}

std::string part_line(const ModulePart& p) {
    std::string text = (p.title.empty() ? p.id : p.title) + " " + p.version + ": " + p.state;
    if (!p.installed_version.empty() && p.installed_version != p.version) text += ", " + p.installed_version + " installed";
    if (p.bytes > 0) text += ", " + size_text(p.bytes);
    if (!p.folder.empty() && p.bytes > 0) text += ", in " + p.folder;
    return text;
}

std::string finding_text(const Finding& f) {
    std::string text = severity_word(f.severity) + ": " + f.summary;
    if (!f.detail.empty()) text += ": " + f.detail;
    if (!f.fix.empty()) text += std::string(text.ends_with('.') ? "" : ".") + " Fix: " + f.fix;
    return text;
}

// The result line of a page operation that ended well.
std::string result_text(std::string_view feature, std::string_view title, const j::Value& value) {
    const j::Value* result = value.find("result");
    if (result == nullptr || result->type() != j::Type::Object) return std::string(title) + ": done.";
    if (feature == "module.install") {
        std::string parts;
        if (const j::Value* list = result->find("parts"); list != nullptr && list->type() == j::Type::Array)
            for (const j::Value& p : list->as_array()) {
                const j::Value* id = p.find("id");
                const j::Value* version = p.find("version");
                const j::Value* state = p.find("state");
                if (id == nullptr || id->type() != j::Type::String) continue;
                parts += (parts.empty() ? "" : ", ") + clean_word(id->as_string()) + " " + (version != nullptr && version->type() == j::Type::String ? clean_word(version->as_string()) : "") + " " +
                         (state != nullptr && state->type() == j::Type::String ? clean_word(state->as_string()) : "");
            }
        return std::string(title) + ": " + (parts.empty() ? std::string("nothing to install.") : parts + ".");
    }
    if (feature == "module.fix") {
        const j::Value* done = result->find("done");
        return std::string(title) + ": " + (done != nullptr && done->type() == j::Type::String ? clean_line(done->as_string(), 400) : std::string("done")) + ".";
    }
    return std::string(title) + ": the runtime is installed.";
}

// What the card says of a platform: a status a person reads, never the engine's state words.
struct PlatformBadge {
    std::string label, kind;
};

PlatformBadge platform_badge(const PlatformRow& row, const RowState& st) {
    switch (st.action) {
        case RowAction::Install:
        case RowAction::InstallTools: return {"Setup needed", "warn"};
        case RowAction::Update: return {"Update available", "info"};
        case RowAction::InstallRuntime:
        case RowAction::AddFeed: return {"Not installed", ""};
        case RowAction::None: break;
    }
    if (!runtime_installed(row)) return {"Not available", ""};
    for (const Finding& f : row.findings)
        if (f.severity == "error") return {"Setup needed", "warn"};
    return {"Ready", "ok"};
}

std::string platform_sentence(const PlatformRow& row, const RowState& st, const PlatformBadge& badge) {
    const std::string size = row.download >= 0 ? " (" + size_text(row.download) + ")" : std::string();
    switch (st.action) {
        case RowAction::Install: return "Install the " + row.name + " runtime and build tools" + size + " to export and run builds.";
        case RowAction::InstallTools: return "Install the " + row.name + " build tools" + size + " to export and run builds.";
        case RowAction::Update: return "A newer version of the " + row.name + " build tools is ready" + size + ".";
        case RowAction::InstallRuntime: return "The " + row.name + " runtime is ready to install from your engine feed.";
        case RowAction::AddFeed: return "Add an engine feed that offers the " + row.name + " runtime to build for it.";
        case RowAction::None: break;
    }
    if (badge.label == "Not available") return "Your engine feeds do not offer the " + row.name + " runtime for this engine.";
    if (badge.label == "Setup needed") return "The " + row.name + " setup has a problem: the technical details name it.";
    return "Runtime and build tools installed. Ready for Build and Run.";
}

std::string action_text(const PlatformRow& row, const RowState& st) {
    const std::string size = row.download >= 0 ? " (" + size_text(row.download) + ")" : std::string();
    switch (st.action) {
        case RowAction::Install:
        case RowAction::InstallTools: return "Install " + row.name + " tools" + size;
        case RowAction::Update: return "Update tools" + size;
        case RowAction::InstallRuntime: return "Install " + row.name;
        case RowAction::AddFeed: return "Add engine feed";
        case RowAction::None: break;
    }
    return st.button;
}

}  // namespace

void HubApp::wire_platforms() {
    ui::Document& doc = document();
    if (ui::Element* e = doc.find("platforms-engine")) {
        e->on_change = [this](ui::Element& dropdown) {
            if (dropdown.selected_index() < platforms_.engines.size()) set_platforms_engine(platforms_.engines[dropdown.selected_index()].commit);
        };
    }
    if (ui::Element* e = doc.find("platforms-refresh")) e->on_click = [this](ui::Element&) { platforms_.dirty = true; };
    if (ui::Element* e = doc.find("platforms-read-cancel")) e->on_click = [this](ui::Element&) { cancel_platform_reads(); };
    if (ui::Element* e = doc.find("licence-decline")) {
        e->on_click = [this](ui::Element&) {
            close_licence_dialog();
            platform_line("Declined: nothing was downloaded or installed.", false);
        };
    }
    if (ui::Element* e = doc.find("licence-accept")) e->on_click = [this](ui::Element&) { accept_licences(); };
}

void HubApp::set_platforms_engine(std::string_view commit) {
    const std::vector<InstalledEngineRef> engines = installed_engines(options_.home);
    const InstalledEngineRef* e = find_engine(engines, commit);
    if (e == nullptr || e->commit == platforms_.engine) return;
    platforms_.engine = e->commit;
    platforms_.rows.clear();
    forget_devices();
    platforms_.read_done = false;
    platforms_.dirty = true;
    // a licence read or dialog was of the engine shown before: it ends, and nothing it asked starts
    if (platforms_.licence_open) close_licence_dialog();
    ++platforms_.asking_generation;
    platforms_.asking = false;
    platforms_.install_client.reset();
    cancel_platform_reads();
}

void HubApp::forget_devices() {
    platforms_.devices.clear();
    ++platforms_.devices_generation;
}

void HubApp::cancel_platform_reads() {
    platforms_.read_stop->store(true);
    platforms_.read_stop = std::make_shared<std::atomic<bool>>(false);
}

void HubApp::platform_line(std::string_view text, bool error) {
    platforms_.line = clean_line(text, 2000);
    platforms_.line_error = error;
    set_line("platforms-line", platforms_.line, error);
}

void HubApp::refresh_platforms() {
    platforms_.dirty = false;
    ui::Document& doc = document();
    platforms_.engines = installed_engines(options_.home);
    std::string refusal;
    const InstalledEngineRef* engine = chosen_engine(platforms_.engines, platforms_.engine, refusal);
    if (engine == nullptr && !platforms_.engine.empty()) engine = chosen_engine(platforms_.engines, {}, refusal);
    if (ui::Element* choice = doc.find("platforms-engine")) {
        std::string choices;
        std::size_t selected = 0;
        for (std::size_t i = 0; i < platforms_.engines.size(); ++i) {
            if (!choices.empty()) choices += ",";
            choices += choice_word(engine_choice_text(platforms_.engines[i].version, platforms_.engines[i].commit, platforms_.engines[i].modules));
            if (engine != nullptr && platforms_.engines[i].commit == engine->commit) selected = i;
        }
        choice->set_attribute("choices", choices);
        choice->set_selected_index(selected);
        choice->set_enabled(!platforms_.engines.empty());
        mark_current_choice(*choice, engine != nullptr && engine->current);
    }
    if (engine == nullptr) {
        ++platforms_.generation;
        platforms_.rows.clear();
        forget_devices();
        platforms_.read_done = platforms_.reading = platforms_.doctor_reading = false;
        platforms_.read = PlatformsRead{};
        platform_line("No engine is installed: the Engines page installs one.", false);
        build_platforms();
        return;
    }
    if (engine->commit != platforms_.read.engine.commit) {
        if (!platforms_.read.engine.commit.empty()) cancel_platform_reads();
        platforms_.rows.clear();
        forget_devices();
        platforms_.read_done = false;
    }
    platforms_.engine = engine->commit;
    const std::uint64_t generation = ++platforms_.generation;
    platforms_.reading = true;
    platforms_.doctor_reading = false;
    build_platforms();
    struct Read {
        PlatformsRead read;
        bool feeds = false;
    };
    auto read = std::make_shared<Read>();
    background_.run(
        [read, state = options_.state, home = options_.home, e = *engine, stop = platforms_.read_stop] {
            read->read = read_platforms(state, home, e, stop.get());
            std::vector<build::FeedSource> sources;
            std::string error;
            read->feeds = build::read_feed_sources(home, sources, error) && !sources.empty();
        },
        [this, read, generation] {
            if (generation != platforms_.generation) return;
            platforms_.reading = false;
            platforms_.read_done = true;
            platforms_.read = std::move(read->read);
            platforms_.feeds = read->feeds;
            const PlatformsRead& r = platforms_.read;
            platforms_.modules = r.modules.ok() ? read_module_list(r.modules.value) : std::vector<ModuleRow>{};
            platforms_.runtimes = r.runtimes.ok() ? read_runtimes(r.runtimes.value) : Runtimes{};
            platforms_.rows = platform_rows(platforms_.modules, platforms_.runtimes, {});
            place_downloads(platforms_.rows, r.plans);
            platforms_.machine.clear();
            platforms_.problems = platforms_.runtimes.problems;
            std::vector<PlatformsView::Devices> devices;
            if (r.devices_gate.empty())
                for (const PlatformRow& row : platforms_.rows) {
                    if (!lists_devices(row.platform)) continue;
                    const auto old = std::find_if(platforms_.devices.begin(), platforms_.devices.end(), [&](const PlatformsView::Devices& d) { return d.platform == row.platform; });
                    devices.push_back(old != platforms_.devices.end() ? *old : PlatformsView::Devices{row.platform, false, false, {}, {}, {}, {}, {}});
                }
            platforms_.devices = std::move(devices);  // a look or a check of this engine goes on, so its button stays off until it ends
            const std::string name = "Engine " + engine_text(r.engine);
            std::vector<std::string> failed;
            bool cancelled = false;
            for (const Answer* a : {&r.modules, &r.runtimes}) {
                cancelled = cancelled || a->failure == Failure::Cancelled;
                if (!a->ok() && a->failure != Failure::Cancelled && !a->sentence.empty()) failed.push_back(a->sentence);
            }
            for (const auto& plan : r.plans) cancelled = cancelled || plan.second.failure == Failure::Cancelled;
            // the result of an operation stays on the line while the page is read again
            if (!r.engine_line.empty()) {
                std::string text = name + ": " + r.engine_line + ".";
                if (!r.module_gate.empty() && r.module_gate != r.engine_line) text += " The Platforms page " + r.module_gate + ".";
                platform_line(text, false);
            } else if (cancelled) {
                platform_line("Cancelled: the platforms of " + name + " were not read; Refresh reads them.", false);
            } else if (!failed.empty()) {
                std::string text;
                for (const std::string& f : failed) text += (text.empty() ? "" : " ") + f + (f.ends_with('.') ? "" : ".");
                platform_line(text, true);
            } else if (platforms_.rows.empty()) {
                platform_line(name + " names no platform.", false);
            }
            platforms_.rebuild = true;
            if (!cancelled && r.engine_line.empty()) read_platform_doctor(generation);
        });
}

void HubApp::read_platform_doctor(std::uint64_t generation) {
    const PlatformsRead& r = platforms_.read;
    const std::vector<std::string> named = doctor_platforms(platforms_.modules, platforms_.runtimes);
    if (!r.doctor_gate.empty() || !r.client || named.empty()) return;
    platforms_.doctor_reading = true;
    auto answer = std::make_shared<Answer>();
    // doctor reads the feeds, so the rows stand before it ends and Cancel ends it
    background_.run([answer, client = *r.client, named, stop = platforms_.read_stop] { *answer = read_doctor(client, named, stop.get()); },
                    [this, answer, generation] {
                        if (generation != platforms_.generation) return;
                        platforms_.doctor_reading = false;
                        platforms_.rebuild = true;
                        if (answer->failure == Failure::Cancelled) {
                            platform_line("Cancelled: doctor's findings were not read; Refresh reads them.", false);
                            return;
                        }
                        if (!answer->ok()) {
                            platform_line(answer->sentence, true);
                            return;
                        }
                        const std::vector<Finding> doctor = read_findings(answer->value);
                        platforms_.rows = platform_rows(platforms_.modules, platforms_.runtimes, doctor);
                        place_downloads(platforms_.rows, platforms_.read.plans);
                        platforms_.machine = machine_findings(doctor, platforms_.rows);
                    });
}

void HubApp::build_platforms() {
    platforms_.rebuild = false;
    ui::Document& doc = document();
    ui::Element* view = doc.find("platforms-list");
    if (view == nullptr) return;
    ui::Element* list = &scroll_content(*view);
    list->clear_children();
    const PlatformsRead& r = platforms_.read;
    const bool busy = platforms_.op != 0 || platforms_.writing || platforms_.asking || platforms_.reading;
    std::string reading;
    if (platforms_.asking) reading = platforms_.asking_text;
    else if (platforms_.reading) reading = "Reading the platforms of engine " + engine_name({}, platforms_.engine, modules_of(platforms_.engines, platforms_.engine)) + " ...";
    else if (platforms_.doctor_reading) reading = "Reading doctor's findings, with the feeds ...";
    if (ui::Element* e = doc.find("platforms-reading")) e->toggle_class("hidden", reading.empty());
    if (ui::Element* e = doc.find("platforms-reading-text")) e->set_text(reading);
    std::size_t connected = 0;
    for (const PlatformsView::Devices& d : platforms_.devices)
        if (d.listed && d.error.empty())
            for (const Device& dev : d.list.devices) connected += dev.usable || device_waits(dev) ? 1u : 0u;
    if (!platforms_.rows.empty()) {
        std::string version;
        for (const InstalledEngineRef& e : platforms_.engines)
            if (e.commit == platforms_.engine) version = e.version;
        ui::Element& summary = add_child(*list, "VisualElement", {}, "hub-summary", {});
        add_child(summary, "Label", "platforms-summary", "hub-summary-title hub-grow", "Build targets for engine " + version);
        if (connected > 0) add_badge(summary, "platforms-connected", "info", std::to_string(connected) + (connected == 1 ? " device connected" : " devices connected"));
    }
    for (std::size_t i = 0; i < platforms_.rows.size(); ++i) {
        const PlatformRow& row = platforms_.rows[i];
        const std::string n = std::to_string(i);
        const RowState st = row_state(row, platforms_.feeds, r.module_gate);
        const PlatformBadge badge = platform_badge(row, st);
        const auto d = std::find_if(platforms_.devices.begin(), platforms_.devices.end(), [&](const PlatformsView::Devices& x) { return x.platform == row.platform; });
        const bool listed = lists_devices(row.platform) && device_list_gate(r).empty() && d != platforms_.devices.end() && d->listed && d->error.empty();
        std::size_t here = 0;
        if (listed)
            for (const Device& dev : d->list.devices) here += dev.usable || device_waits(dev) ? 1u : 0u;
        ui::Element& box = add_child(*list, "VisualElement", "platform-row-" + n, "hub-card hub-plat-card", {});
        ui::Element& top = add_child(box, "VisualElement", {}, "hub-row", {});
        add_icon(add_child(top, "VisualElement", "platform-icon-" + n, "hub-plat-tile " + badge.kind, {}), {}, "monitor");
        ui::Element& copy = add_child(top, "VisualElement", {}, "hub-plat-copy", {});
        ui::Element& title = add_child(copy, "VisualElement", {}, "hub-row", {});
        add_child(title, "Label", "platform-name-" + n, "hub-plat-name", row.name);
        add_badge(title, "platform-badge-" + n, badge.kind, badge.label);
        std::string sentence = platform_sentence(row, st, badge);
        if (listed) sentence += here == 0 ? " No device connected." : " " + std::to_string(here) + (here == 1 ? " device connected." : " devices connected.");
        add_child(copy, "Label", "platform-sentence-" + n, "hub-plat-desc", sentence);
        if (st.verify_remove) {
            add_child(top, "Button", "platform-verify-" + n, "hub-button", "Verify").on_click = [this, platform = row.platform](ui::Element&) { platform_verify(platform); };
            add_child(top, "Button", "platform-remove-" + n, "hub-button", "Remove").on_click = [this, platform = row.platform](ui::Element&) { platform_remove(platform); };
            for (const char* id : {"platform-verify-", "platform-remove-"})
                if (ui::Element* b = doc.find(std::string(id) + n)) b->set_enabled(!busy);
        }
        if (st.action != RowAction::None) {
            ui::Element& b = add_child(top, "Button", "platform-action-" + n, st.action == RowAction::AddFeed ? "hub-button" : "hub-button hub-button-primary", action_text(row, st));
            b.set_enabled(!busy || st.action == RowAction::AddFeed);
            b.on_click = [this, platform = row.platform, action = st.action](ui::Element&) {
                if (action == RowAction::AddFeed) {
                    show_page("engines");
                    return;
                }
                if (action == RowAction::InstallRuntime) {
                    const PlatformRow* rw = row_of(platforms_, platform);
                    Params p;
                    p.platform = platform;
                    start_platform_op(platforms_.read.client, "export.install.progress", std::move(p), "Install the " + (rw != nullptr ? rw->name : platform) + " runtime", {});
                    return;
                }
                platform_install(platform, action);
            };
        } else if (badge.label == "Ready" && !st.verify_remove) {
            add_child(top, "Label", "platform-installed-" + n, "hub-installed", "Installed");
        }
        // the technical details: built always, shown when opened, so their lines keep their names
        std::size_t to_install = 0;
        if (row.has_module)
            for (const ModulePart& part : row.module.parts) to_install += part.state == "ready" ? 0u : 1u;
        std::string summary = "Technical details";
        if (to_install > 0) summary += " \xC2\xB7 " + std::to_string(to_install) + (to_install == 1 ? " tool to install" : " tools to install");
        std::size_t problems = 0;
        for (const Finding& f : row.findings) problems += f.severity == "ok" ? 0u : 1u;
        if (problems > 0) summary += " \xC2\xB7 " + std::to_string(problems) + (problems == 1 ? " finding" : " findings");
        if (listed) summary += " \xC2\xB7 " + std::to_string(d->list.devices.size()) + (d->list.devices.size() == 1 ? " device listed" : " devices listed");
        const bool open = std::find(tech_open_.begin(), tech_open_.end(), row.platform) != tech_open_.end();
        ui::Element& line = add_child(box, "VisualElement", {}, "hub-disclosure-row", {});
        add_disclosure(line, "platform-details-" + n, open, summary).on_click = [this, platform = row.platform](ui::Element&) {
            const auto it = std::find(tech_open_.begin(), tech_open_.end(), platform);
            if (it == tech_open_.end()) tech_open_.push_back(platform);
            else tech_open_.erase(it);
            platforms_.rebuild = true;
        };
        ui::Element& tech = add_child(box, "VisualElement", "platform-tech-" + n, open ? "hub-tech" : "hub-tech hidden", {});
        add_child(tech, "Label", "platform-state-" + n, "hub-tech-line", st.text);
        if (row.has_module)
            for (std::size_t k = 0; k < row.module.parts.size(); ++k)
                add_child(tech, "Label", "platform-part-" + n + "-" + std::to_string(k), "hub-tech-line", part_line(row.module.parts[k]));
        std::size_t shown = 0;
        for (const Finding& f : row.findings) {
            if (f.severity == "ok") continue;
            const std::string k = n + "-" + std::to_string(shown++);
            ui::Element& fl = add_child(tech, "VisualElement", "platform-finding-" + k, "hub-row hub-finding " + f.severity, {});
            add_child(fl, "Label", "platform-finding-text-" + k, "hub-tech-line hub-finding-text " + f.severity, finding_text(f));
            const FixRoute route = fix_route(row, f);
            const bool offered = route == FixRoute::Module    ? r.fix_gate.empty()
                                 : route == FixRoute::Runtime ? r.client && r.client->gate("export.install.progress").offered
                                                              : false;
            if (!offered) continue;
            ui::Element& fix = add_child(fl, "Button", "platform-fix-" + k, "hub-button", "Fix");
            fix.set_enabled(!busy);
            fix.on_click = [this, platform = row.platform, f](ui::Element&) {
                if (const PlatformRow* rw = row_of(platforms_, platform)) platform_fix(*rw, f);
            };
        }
        if (!lists_devices(row.platform)) continue;
        if (const std::string gate = device_list_gate(r); !gate.empty()) {
            add_child(tech, "Label", "platform-devices-" + n, "hub-tech-line", "Devices: " + gate);
            continue;
        }
        if (d == platforms_.devices.end()) continue;
        ui::Element& look = add_child(tech, "Button", "platform-devices-look-" + n, "hub-button", d->reading ? "Looking ..." : "Look for connected devices");
        look.set_enabled(!d->reading && d->checking.empty());
        look.on_click = [this, platform = row.platform](ui::Element&) { look_for_devices(platform); };
        if (!d->error.empty()) add_child(tech, "Label", "platform-devices-" + n, "hub-tech-line", "Devices: " + d->error);
        else if (d->listed && d->list.devices.empty()) add_child(tech, "Label", "platform-devices-" + n, "hub-tech-line", no_device_line(d->list, row.platform));
        for (std::size_t k = 0; d->error.empty() && d->listed && k < d->list.devices.size(); ++k) {
            const Device& dev = d->list.devices[k];
            const std::string at = n + "-" + std::to_string(k);
            if (!device_waits(dev)) {
                add_child(tech, "Label", "platform-device-" + at, dev.usable ? "hub-tech-line" : "hub-tech-line unusable", device_line(dev));
                continue;
            }
            ui::Element& waiting = add_child(tech, "VisualElement", {}, "hub-row hub-finding", {});
            add_child(waiting, "Label", "platform-device-" + at, "hub-tech-line hub-finding-text", device_line(dev) + (d->check_id == dev.id ? ". Not checked: " + d->check_error : ""));
            ui::Element& check = add_child(waiting, "Button", "platform-device-check-" + at, "hub-button", d->checking == dev.id ? "Checking ..." : "Check this device");
            check.set_enabled(d->checking.empty());
            check.on_click = [this, platform = row.platform, id = dev.id](ui::Element&) { check_device(platform, id); };
        }
        if (d->error.empty() && d->listed && !d->list.tool.empty()) add_child(tech, "Label", "platform-devices-tool-" + n, "hub-tech-line", "Listed with " + d->list.tool);
    }
    if (!platforms_.machine.empty() || !platforms_.problems.empty()) {
        std::size_t issues = platforms_.problems.size();
        for (const Finding& f : platforms_.machine) issues += f.severity == "ok" ? 0u : 1u;
        ui::Element& box = add_child(*list, "VisualElement", "platforms-machine", "hub-card hub-plat-card", {});
        ui::Element& top = add_child(box, "VisualElement", {}, "hub-row", {});
        add_icon(add_child(top, "VisualElement", {}, issues == 0 ? "hub-plat-tile ok" : "hub-plat-tile warn", {}), {}, "monitor");
        ui::Element& copy = add_child(top, "VisualElement", {}, "hub-plat-copy", {});
        ui::Element& title = add_child(copy, "VisualElement", {}, "hub-row", {});
        add_child(title, "Label", "platforms-machine-title", "hub-plat-name", "This computer");
        add_badge(title, "platforms-machine-badge", issues == 0 ? "ok" : "warn", issues == 0 ? std::string("Ready") : std::to_string(issues) + (issues == 1 ? " issue" : " issues"));
        add_child(copy, "Label", {}, "hub-plat-desc", "Checks of this computer that every platform relies on: disk space, the C# toolchain, the engine feeds.");
        const bool open = std::find(tech_open_.begin(), tech_open_.end(), "machine") != tech_open_.end();
        ui::Element& line = add_child(box, "VisualElement", {}, "hub-disclosure-row", {});
        add_disclosure(line, "platforms-machine-details", open, "Technical details").on_click = [this](ui::Element&) {
            const auto it = std::find(tech_open_.begin(), tech_open_.end(), "machine");
            if (it == tech_open_.end()) tech_open_.emplace_back("machine");
            else tech_open_.erase(it);
            platforms_.rebuild = true;
        };
        ui::Element& tech = add_child(box, "VisualElement", "platforms-machine-tech", open ? "hub-tech" : "hub-tech hidden", {});
        for (std::size_t k = 0; k < platforms_.machine.size(); ++k)
            add_child(tech, "Label", "platforms-machine-" + std::to_string(k), "hub-tech-line " + platforms_.machine[k].severity, finding_text(platforms_.machine[k]));
        for (std::size_t k = 0; k < platforms_.problems.size(); ++k) add_child(tech, "Label", "platforms-problem-" + std::to_string(k), "hub-tech-line", platforms_.problems[k]);
    }
    main_window().dirty = true;
}

void HubApp::look_for_devices(const std::string& platform) {
    const auto d = std::find_if(platforms_.devices.begin(), platforms_.devices.end(), [&](const PlatformsView::Devices& x) { return x.platform == platform; });
    if (d == platforms_.devices.end() || d->reading || !d->checking.empty() || !platforms_.read.client || !device_list_gate(platforms_.read).empty()) return;
    d->reading = true;
    platforms_.rebuild = true;
    auto answer = std::make_shared<Answer>();
    background_.run(
        [answer, client = *platforms_.read.client, platform, stop = platforms_.read_stop] {
            Params p;
            p.platform = platform;
            *answer = client.query("devices", p, stop.get());
        },
        [this, answer, platform, generation = platforms_.devices_generation] {
            if (generation != platforms_.devices_generation) return;
            for (PlatformsView::Devices& x : platforms_.devices) {
                if (x.platform != platform) continue;
                x.reading = false;
                platforms_.rebuild = true;
                if (answer->failure == Failure::Cancelled) return;
                x.error = answer->ok() ? std::string() : answer->sentence;
                if (!answer->ok()) return;
                x.list = read_devices(answer->value);
                x.listed = true;
                // a new look offers every check again
                x.check_id.clear();
                x.check_error.clear();
            }
        });
}

void HubApp::check_device(const std::string& platform, const std::string& id) {
    const auto d = std::find_if(platforms_.devices.begin(), platforms_.devices.end(), [&](const PlatformsView::Devices& x) { return x.platform == platform; });
    if (d == platforms_.devices.end() || !d->checking.empty() || id.empty() || !platforms_.read.client) return;
    d->checking = id;
    d->check_id.clear();
    d->check_error.clear();
    platforms_.rebuild = true;
    auto answer = std::make_shared<Answer>();
    background_.run(
        [answer, client = *platforms_.read.client, platform, id, stop = platforms_.read_stop] {
            Params p;
            p.platform = platform;
            p.device = id;
            *answer = client.query("devices", p, stop.get());
        },
        [this, answer, platform, id, generation = platforms_.devices_generation] {
            if (generation != platforms_.devices_generation) return;
            for (PlatformsView::Devices& x : platforms_.devices) {
                if (x.platform != platform) continue;
                x.checking.clear();
                platforms_.rebuild = true;
                if (answer->failure == Failure::Cancelled) return;
                if (!answer->ok()) {
                    x.check_id = id;
                    x.check_error = answer->sentence;
                    return;
                }
                x.check_id = id;
                x.check_error = "it is no longer connected";
                const DeviceList list = read_devices(answer->value);
                for (const Device& dev : list.devices) {
                    if (dev.id != id) continue;
                    x.check_error = dev.why.empty() ? dev.state : dev.why;
                    if (!dev.asked) continue;
                    x.check_id.clear();
                    x.check_error.clear();
                    for (Device& shown : x.list.devices)
                        if (shown.id == id && device_waits(shown)) shown = dev;
                }
            }
        });
}

void HubApp::platform_install(const std::string& platform, RowAction action) {
    const PlatformRow* row = row_of(platforms_, platform);
    if (row == nullptr || !platforms_.read.client || platforms_.op != 0 || platforms_.writing || platforms_.asking) return;
    const std::shared_ptr<EngineClient> client = platforms_.read.client;
    const std::uint64_t asked = ++platforms_.asking_generation;
    platforms_.asking = true;
    platforms_.asking_text = "Reading the licence texts of the " + row->name + " tools ...";
    platforms_.install_client = client;
    platforms_.install_platform = platform;
    platforms_.install_runtime = action == RowAction::Install && runtime_offered(*row) && !runtime_installed(*row);
    platforms_.rebuild = true;
    struct Read {
        Answer plan, licences;
    };
    auto read = std::make_shared<Read>();
    background_.run(
        [read, client = *client, platform, stop = platforms_.read_stop] {
            Params p;
            p.platform = platform;
            read->plan = client.query("module.plan", p, stop.get());
            if (read->plan.ok()) read->licences = client.query("module.licence", p, stop.get());
        },
        [this, read, asked, name = row->name] {
            if (asked != platforms_.asking_generation) return;
            platforms_.asking = false;
            platforms_.rebuild = true;
            const Answer& failed = !read->plan.ok() ? read->plan : read->licences;
            if (failed.failure == Failure::Cancelled) {
                platform_line("Cancelled: nothing of the " + name + " tools was downloaded or installed.", false);
                return;
            }
            if (!failed.ok()) {
                platform_line(failed.sentence, true);
                return;
            }
            platforms_.plan = read_module_plan(read->plan.value);
            platforms_.licences.clear();
            for (LicenceText& l : read_licences(read->licences.value))
                if (!l.accepted) platforms_.licences.push_back(std::move(l));
            platform_line("", false);
            // every text this user accepted before is in the engine's record: nothing to ask, the install starts
            if (platforms_.licences.empty()) {
                accept_licences();
                return;
            }
            // the dialog opens over its own page only
            if (page_ != "platforms") {
                platform_line("Install the " + name + " tools: the licence was read while another page was shown; nothing was installed.", false);
                return;
            }
            show_licence_dialog();
        });
}

void HubApp::show_licence_dialog() {
    ui::Document& doc = document();
    const PlatformRow* row = row_of(platforms_, platforms_.install_platform);
    const std::string name = row != nullptr ? row->name : platforms_.install_platform;
    platforms_.licence_open = true;
    platforms_.licence_refusals.clear();
    if (ui::Element* e = doc.find("licence-title")) e->set_text("Install the " + name + " tools: read and accept the licence");
    if (ui::Element* list = doc.find("licence-parts")) {
        list->clear_children();
        std::int64_t total = 0;
        for (std::size_t k = 0; k < platforms_.plan.parts.size(); ++k) {
            const PlanPart& p = platforms_.plan.parts[k];
            total += p.size;
            add_child(*list, "Label", "licence-part-" + std::to_string(k), "hub-platform-line", p.id + ": " + p.file + ", " + size_text(p.size));
        }
        add_child(*list, "Label", "licence-total", "hub-platform-line", "Downloads " + size_text(total) + (platforms_.install_runtime ? ", after the runtime" : "") + ".");
    }
    if (ui::Element* view = doc.find("licence-texts")) {
        ui::Element* texts = &scroll_content(*view);
        texts->clear_children();
        for (std::size_t k = 0; k < platforms_.licences.size(); ++k) {
            const LicenceText& l = platforms_.licences[k];
            const std::string i = std::to_string(k);
            std::string refusal;
            (void)acceptance(l, refusal);
            if (!refusal.empty()) platforms_.licence_refusals.push_back(refusal);
            add_child(*texts, "Label", "licence-name-" + i, "hub-section-title", l.id + ", SHA-256 " + clean_word(l.sha256));
            add_child(*texts, "Label", "licence-source-" + i, "hub-platform-line", "Read from " + l.source);
            // one label per line of the text, so its line breaks stand as written
            const std::string shown = licence_shown(l.text);
            std::size_t start = 0, line = 0;
            while (start <= shown.size()) {
                const std::size_t end = std::min(shown.find('\n', start), shown.size());
                const std::string text = shown.substr(start, end - start);
                add_child(*texts, "Label", "licence-text-" + i + "-" + std::to_string(line++), "hub-licence-text", text.empty() ? std::string(" ") : text);
                start = end + 1;
            }
            if (l.terms_url.starts_with("https://")) {
                add_child(*texts, "Button", "licence-terms-" + i, "hub-link", "Open the current terms").on_click = [this, url = l.terms_url](ui::Element&) {
                    platforms_.opened_terms = url;
                    if (options_.person && !options_.headless && !batch_run()) (void)platform::open_in_default_app(url);
                };
            }
        }
    }
    if (ui::Element* links = doc.find("licence-links")) {
        links->clear_children();
        std::size_t k = 0;
        for (const PlanLicence& l : platforms_.plan.licences) {
            if (l.accept) continue;
            const std::string i = std::to_string(k++);
            ui::Element& row_box = add_child(*links, "VisualElement", {}, "hub-finding", {});
            add_child(row_box, "Label", "licence-link-" + i, "hub-finding-text", (l.title.empty() ? l.id : l.title) + ": its terms ask for no acceptance here.");
            if (l.terms_url.starts_with("https://"))
                add_child(row_box, "Button", "licence-link-open-" + i, "hub-link", "Open its terms").on_click = [this, url = l.terms_url](ui::Element&) {
                    platforms_.opened_terms = url;
                    if (options_.person && !options_.headless && !batch_run()) (void)platform::open_in_default_app(url);
                };
        }
    }
    std::string refused;
    for (const std::string& r : platforms_.licence_refusals) refused += (refused.empty() ? "" : " ") + r + ".";
    set_line("licence-line", refused, !refused.empty());
    if (ui::Element* e = doc.find("licence-accept")) e->toggle_class("hidden", !platforms_.licence_refusals.empty());
    if (ui::Element* e = doc.find("licence-scrim")) e->remove_class("hidden");
    focus_when_shown("licence-decline");
}

void HubApp::close_licence_dialog() {
    platforms_.licence_open = false;
    platforms_.licences.clear();
    if (ui::Element* e = document().find("licence-scrim")) e->add_class("hidden");
    main_window().dirty = true;
}

void HubApp::accept_licences() {
    // every acceptance names the hash of the text the dialog showed; one that cannot is no acceptance and nothing starts
    std::vector<std::string> accept;
    for (const LicenceText& l : platforms_.licences) {
        std::string refusal;
        const std::string word = acceptance(l, refusal);
        if (word.empty()) {
            set_line("licence-line", refusal, true);
            return;
        }
        accept.push_back(word);
    }
    close_licence_dialog();
    const std::shared_ptr<EngineClient> client = platforms_.install_client;
    if (!client) return;
    const PlatformRow* row = row_of(platforms_, platforms_.install_platform);
    const std::string name = row != nullptr ? row->name : platforms_.install_platform;
    Params p;
    p.platform = platforms_.install_platform;
    if (platforms_.install_runtime) {
        start_platform_op(client, "export.install.progress", std::move(p), "Install " + name, AfterRuntime{platforms_.install_platform, std::move(accept)});
        return;
    }
    p.accept = std::move(accept);
    start_platform_op(client, "module.install", std::move(p), "Install the " + name + " tools", {});
}

void HubApp::start_platform_op(const std::shared_ptr<EngineClient>& client, std::string_view feature, Params p, std::string title, AfterRuntime after) {
    if (!client || platforms_.op != 0 || platforms_.writing) return;
    std::string why;
    const std::uint64_t id = client->start(ops_, feature, p, title, why);
    if (id == 0) {
        platform_line(why, true);
        platforms_.dirty = true;
        return;
    }
    platforms_.op = id;
    platform_line("", false);
    platforms_.rebuild = true;
    watched_.push_back(Watched{id, [this, client, f = std::string(feature), title, after = std::move(after)](const platform::OperationState& st) mutable {
                                   platforms_.op = 0;
                                   const Answer a = client->finished(f, st);
                                   // the runtime is in: the tools follow on the same engine under the same title, with the acceptance the person gave
                                   if (a.ok() && !after.platform.empty()) {
                                       Params q;
                                       q.platform = after.platform;
                                       q.accept = std::move(after.accept);
                                       start_platform_op(client, "module.install", std::move(q), title, {});
                                       return;
                                   }
                                   // the page is read again once, when the chain ended
                                   platforms_.dirty = true;
                                   if (a.failure == Failure::Cancelled) {
                                       platform_line(title + " was cancelled: a part that was not finished is not in place.", false);
                                       return;
                                   }
                                   if (!a.ok()) {
                                       platform_line(a.sentence.empty() ? title + " failed: hub.log says why." : a.sentence, true);
                                       return;
                                   }
                                   platform_line(result_text(f, title, a.value), false);
                               }});
    build_status();
}

void HubApp::platform_verify(const std::string& platform) {
    const PlatformRow* row = row_of(platforms_, platform);
    if (row == nullptr || !platforms_.read.client || platforms_.writing || platforms_.asking) return;
    const std::string name = row->name;
    const std::uint64_t asked = ++platforms_.asking_generation;
    platforms_.asking = true;
    platforms_.asking_text = "Verifying the " + name + " tools ...";
    platforms_.rebuild = true;
    auto answer = std::make_shared<Answer>();
    background_.run(
        [answer, client = *platforms_.read.client, platform, stop = platforms_.read_stop] {
            Params p;
            p.platform = platform;
            *answer = client.query("module.verify", p, stop.get());
        },
        [this, answer, name, asked] {
            if (asked != platforms_.asking_generation) return;
            platforms_.asking = false;
            platforms_.rebuild = true;
            if (answer->failure == Failure::Cancelled) {
                platform_line("Cancelled: the " + name + " tools were not verified.", false);
                return;
            }
            if (!answer->ok()) {
                platform_line(answer->sentence, true);
                return;
            }
            const std::vector<Finding> findings = read_findings(answer->value);
            std::vector<std::string> lines;
            bool bad = false;
            for (const Finding& f : findings) {
                lines.push_back(finding_text(f));
                bad = bad || f.severity == "error";
            }
            show_box("The " + name + " tools " + (bad ? std::string("do not verify:") : std::string("verify:")), lines, "OK", false, {});
        });
}

void HubApp::platform_remove(const std::string& platform) {
    const PlatformRow* row = row_of(platforms_, platform);
    if (row == nullptr || !platforms_.read.client || platforms_.op != 0 || platforms_.writing || platforms_.asking) return;
    std::vector<std::string> lines;
    for (const ModulePart& p : row->module.parts)
        if (p.bytes > 0) lines.push_back(part_line(p));
    const std::string name = row->name;
    show_box("Remove the " + name + " tools from the tool home? Another installed engine that needs them installs them again.", lines, "Remove", true,
             [this, platform, name, client = platforms_.read.client] {
        if (platforms_.op != 0 || platforms_.writing) return;
        platforms_.writing = true;
        platforms_.write_title = "Remove the " + name + " tools";
        platform_line(platforms_.write_title + ": running", false);
        platforms_.rebuild = true;
        auto answer = std::make_shared<Answer>();
        // a removal deletes folders: it has the fix limit and no Cancel, so it never stops in the middle of one
        background_.run(
            [answer, client = *client, platform] {
                Params p;
                p.platform = platform;
                *answer = client.query("module.remove", p);
            },
            [this, answer] {
                platforms_.writing = false;
                platforms_.dirty = true;
                if (!answer->ok()) {
                    platform_line(platforms_.write_title + ": " + answer->sentence, true);
                    return;
                }
                std::string removed;
                if (const j::Value* list = answer->value.find("removed"); list != nullptr && list->type() == j::Type::Array)
                    for (const j::Value& r : list->as_array())
                        if (r.type() == j::Type::String) removed += (removed.empty() ? "" : ", ") + clean_line(r.as_string(), 200);
                platform_line(platforms_.write_title + ": " + (removed.empty() ? std::string("nothing was installed.") : "removed " + removed + "."), false);
                if (quit_asked_) show_quit_dialog(operation_running());
            });
    });
}

void HubApp::platform_fix(const PlatformRow& row, const Finding& f) {
    Params p;
    p.platform = row.platform;
    if (fix_route(row, f) == FixRoute::Runtime) {
        start_platform_op(platforms_.read.client, "export.install.progress", std::move(p), "Install the " + row.name + " runtime", {});
        return;
    }
    p.finding = f.id;
    start_platform_op(platforms_.read.client, "module.fix", std::move(p), "Fix " + f.id, {});
}

}  // namespace jage::hub
