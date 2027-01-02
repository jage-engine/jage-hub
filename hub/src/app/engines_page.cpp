// The Engines page of the window: installed engines, what the feeds offer, the feeds, and their operations.
#include <algorithm>
#include <cstdio>
#include <initializer_list>
#include <memory>
#include <string>
#include <utility>

#include "app/elements.hpp"
#include "app/hub_app.hpp"
#include "app/look.hpp"
#include "plain_words.hpp"
#include "projects.hpp"
#include "public_source.hpp"
#include "settings.hpp"
#include "state.hpp"
#include "jage/core/diagnostics.hpp"
#include "jage/core/json.hpp"
#include "jage/platform/dialog.hpp"
#include "jage/platform/file.hpp"
#include "jage/ui/document.hpp"

namespace jage::hub {

namespace {

namespace j = core::json;

std::string mib_text(std::uint64_t bytes) {
    char text[32];
    std::snprintf(text, sizeof text, "%.1f MiB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    return text;
}

std::string contract_line(const Handshake& h) {
    switch (standing(h)) {
        case Standing::Speaks: return {};
        case Standing::BeforeHub: return "built before JAGE Hub (" + clean_line(h.version_text, 120) + ")";
        case Standing::DoesNotStart: {
            const std::string why = h.why.empty() ? std::string() : ": " + clean_line(h.why, 200);
            return "does not start on this system" + why;
        }
        case Standing::OlderMajor:
        case Standing::NewerMajor: return standing_text(h);
    }
    return {};
}

std::string member_text(const j::Value& v, std::string_view key) {
    const j::Value* m = v.type() == j::Type::Object ? v.find(key) : nullptr;
    return m != nullptr && m->type() == j::Type::String ? clean_line(m->as_string(), 2000) : std::string();
}

std::string member_number(const j::Value& v, std::string_view key) {
    const j::Value* m = v.find(key);
    return std::to_string(m != nullptr && m->type() == j::Type::Int ? m->as_int() : 0);
}

std::vector<build::InstalledEngine> installed_of(const std::vector<EngineRow>& rows) {
    std::vector<build::InstalledEngine> out;
    for (const EngineRow& r : rows) out.push_back(r.engine);
    return out;
}

// who a feed is in a plain sentence
std::string server_words(const FeedRow& f) { return f.open_source ? std::string("The JAGE download server") : "The source " + f.name; }

// the public source is titled by what it gives out, a team's by its own name
std::string source_title(const FeedRow& f) { return f.open_source ? std::string("JAGE releases") : f.name; }

std::string feed_state(const FeedRow& f) {
    const std::string plain = plain_words(trouble_of(f.error), server_words(f));
    return "not checked: " + (plain.empty() ? window_sentence(f.error) : plain);
}

std::string plural(std::size_t n, std::string_view one, std::string_view many) { return std::to_string(n) + " " + std::string(n == 1 ? one : many); }

}  // namespace

std::string window_sentence(std::string_view sentence) {
    std::string s = library_sentence(sentence);
    const auto swap = [&s](std::string_view from, std::string_view to) {
        for (std::size_t at = s.find(from); at != std::string::npos; at = s.find(from, at + to.size())) s.replace(at, from.size(), to);
    };
    swap(": --token-file <file>, or JAGE_EXPORT_TOKEN naming the file", ": choose its token file or an access file");
    swap("--pin is the SHA-256", "the pin is the SHA-256");
    swap("--pin ", "the pin ");
    return s;
}

std::string update_text(const j::Value& result) {
    const j::Value* updated = result.type() == j::Type::Object ? result.find("updated") : nullptr;
    const j::Value* engine = result.type() == j::Type::Object ? result.find("engine") : nullptr;
    const std::string name = engine != nullptr ? engine_name(member_text(*engine, "version"), member_text(*engine, "commit")) : std::string("?");
    std::string text = updated != nullptr && updated->type() == j::Type::Bool && updated->as_bool() ? "Engine " + name + " is current."
                                                                                                    : "Nothing newer: engine " + name + " stays current.";
    if (const j::Value* steps = result.find("platforms"); steps != nullptr && steps->type() == j::Type::Array)
        for (const j::Value& st : steps->as_array()) {
            const std::string detail = member_text(st, "detail");
            text += " Export package " + clean_word(member_text(st, "platform")) + ": " + clean_word(member_text(st, "state")) + (detail.empty() ? "." : " (" + detail + ").");
        }
    if (const j::Value* removed = result.find("removed"); removed != nullptr && removed->type() == j::Type::Array && !removed->as_array().empty())
        text += " Removed " + plural(removed->as_array().size(), "older engine.", "older engines.");
    if (const j::Value* warnings = result.find("warnings"); warnings != nullptr && warnings->type() == j::Type::Array)
        for (const j::Value& w : warnings->as_array())
            if (w.type() == j::Type::String) {
                std::string line = window_sentence(w.as_string());
                // the console's warning names its feed
                if (line.starts_with("feed ")) line.replace(0, 4, "source");
                if (!line.empty() && line.front() >= 'a' && line.front() <= 'z') line.front() = static_cast<char>(line.front() - 'a' + 'A');
                text += " " + line + (line.ends_with('.') ? "" : ".");
            }
    return text;
}

void HubApp::refresh_engines() {
    engines_dirty_ = false;
    if (!feeds_read_) {
        std::string error;
        std::vector<FeedRow> feeds;
        if (!configured_feeds(options_.home, feeds, error)) set_line("engines-status", error, true);
        available_ = Available{};
        available_.feeds = std::move(feeds);
    }
    if (ui::Element* e = document().find("engines-check-feeds")) e->set_checked(hub::check_feeds(read_settings(options_.state)));
    build_feed_rows();
    build_available_rows();
    if (engines_loading_) {
        // a second refresh while one reads starts after it
        engines_dirty_ = true;
        return;
    }
    engines_loading_ = true;
    struct Read {
        std::vector<EngineRow> rows;
        std::vector<std::string> problems;
        std::string error;
    };
    auto read = std::make_shared<Read>();
    // each engine without a cached handshake is asked once: a query, so never on the window's thread
    background_.run([read, state = options_.state, home = options_.home] { read->rows = ::jage::hub::engine_rows(state, home, read->problems, read->error); },
                    [this, read] {
                        engines_loading_ = false;
                        engine_rows_ = std::move(read->rows);
                        engine_problems_ = std::move(read->problems);
                        if (!read->error.empty()) set_line("engines-status", read->error, true);
                        if (feeds_read_) settle_available(available_, installed_of(engine_rows_));
                        build_engine_rows();
                        build_available_rows();
                    });
}

namespace {

// an engine package's build platform as a person names the machine
std::string system_name(std::string_view system) {
    if (system == "macos-arm64") return "Apple Silicon";
    if (system == "macos-x86_64") return "Intel Mac";
    if (system == "windows-x86_64") return "Windows x64";
    if (system == "windows-arm64") return "Windows on Arm";
    if (system == "linux-x86_64") return "Linux x64";
    if (system == "linux-arm64") return "Linux on Arm";
    return clean_word(system);
}

std::string thousands(std::size_t n) {
    std::string digits = std::to_string(n), out;
    for (std::size_t i = 0; i < digits.size(); ++i) {
        if (i > 0 && (digits.size() - i) % 3 == 0) out += ',';
        out += digits[i];
    }
    return out;
}

std::string comma_list(std::initializer_list<std::string> parts) {
    std::string out;
    for (const std::string& p : parts)
        if (!p.empty()) out += (out.empty() ? "" : ", ") + p;
    return out;
}

}  // namespace

void HubApp::build_engine_rows() {
    ui::Document& doc = document();
    ui::Element* list = doc.find("engines-installed");
    if (list == nullptr) return;
    list->clear_children();
    if (ui::Element* title = doc.find("engines-installed-title")) title->set_text("Installed versions (" + std::to_string(engine_rows_.size()) + ")");
    for (std::size_t i = 0; i < engine_rows_.size(); ++i) {
        const EngineRow& r = engine_rows_[i];
        const std::string n = std::to_string(i), commit = r.commit();
        const build::ExportManifest& m = r.engine.manifest;
        const Standing st = standing(r.handshake);
        ui::Element& card = add_child(*list, "VisualElement", "engine-row-" + n, r.engine.current ? "hub-card hub-engine-card current" : "hub-card hub-engine-card", {});
        ui::Element& row = add_child(card, "VisualElement", {}, "hub-row", {});
        ui::Element& text = add_child(row, "VisualElement", {}, "hub-engine-text", {});
        ui::Element& head = add_child(text, "VisualElement", {}, "hub-engine-head", {});
        add_child(head, "Label", "engine-name-" + n, "hub-engine-title", "JAGE Engine " + clean_word(m.engine_version) + module_words(commit, r.modules));
        if (r.engine.current) add_badge(head, "engine-current-" + n, "ok", "Current");
        add_child(head, "Label", "engine-commit-" + n, "hub-chip", short_commit(commit));
        if (!m.system.empty()) add_child(head, "Label", "engine-system-" + n, "hub-chip", system_name(m.system));
        const bool modular = !modules_key(commit).empty();
        const std::string location = modular ? (r.modules.empty() ? "With modules" : "Modules: " + r.modules) : clean_line(r.engine.folder, 2000);
        add_child(text, "Label", "engine-path-" + n, "hub-engine-path", location + " \xC2\xB7 " + thousands(m.files.size()) + (m.files.size() == 1 ? " file" : " files"));
        // a public engine this Hub speaks with has nothing more to say; what differs from that stands here
        const std::string detail = comma_list({modular ? commit : std::string(), m.access == "public" ? std::string() : "class " + clean_word(m.access), contract_line(r.handshake)});
        if (!detail.empty()) add_child(text, "Label", "engine-detail-" + n, "hub-engine-detail", detail);
        // what an engine that does not start keeps: Verify and Remove
        if (!r.engine.current && st != Standing::DoesNotStart)
            add_child(row, "Button", "engine-use-" + n, "hub-button", "Use").on_click = [this, commit](ui::Element&) { engine_action("use", commit); };
        add_child(row, "Button", "engine-verify-" + n, "hub-button", "Verify").on_click = [this, commit](ui::Element&) { engine_action("verify", commit); };
        add_child(row, "Button", "engine-reveal-" + n, "hub-button", "Reveal Folder").on_click = [this, folder = r.engine.folder](ui::Element&) { show_folder(folder, "engines-status"); };
        add_child(row, "Button", "engine-remove-" + n, "hub-button", "Remove").on_click = [this, commit](ui::Element&) { engine_action("remove", commit); };
        if (st == Standing::Speaks) add_child(row, "Button", "engine-platforms-" + n, "hub-button", "Platforms").on_click = [this](ui::Element&) { show_page("platforms"); };
    }
    for (std::size_t i = 0; i < engine_problems_.size(); ++i) {
        const std::string n = std::to_string(i), problem = engine_problems_[i];
        const std::string commit = problem.substr(0, problem.find(": "));
        ui::Element& card = add_child(*list, "VisualElement", "engine-problem-" + n, "hub-card hub-engine-card problem", {});
        ui::Element& row = add_child(card, "VisualElement", {}, "hub-row", {});
        ui::Element& text = add_child(row, "VisualElement", {}, "hub-engine-text", {});
        add_child(text, "Label", "engine-problem-text-" + n, "hub-engine-title hub-engine-name", problem);
        if (commit_word(commit))
            add_child(row, "Button", "engine-problem-remove-" + n, "hub-button", "Remove").on_click = [this, commit](ui::Element&) { engine_action("remove", commit); };
    }
    main_window().dirty = true;
}

void HubApp::build_available_rows() {
    ui::Document& doc = document();
    ui::Element* list = doc.find("engines-available");
    if (list == nullptr) return;
    list->clear_children();
    std::size_t n = 0;
    for (const FeedRow& f : available_.feeds)
        for (const Offer& o : f.offers) {
            const std::string i = std::to_string(n++);
            ui::Element& row = add_child(*list, "VisualElement", "available-row-" + i, "hub-engine-row", {});
            ui::Element& text = add_child(row, "VisualElement", {}, "hub-engine-text", {});
            add_child(text, "Label", "available-name-" + i, "hub-engine-name", engine_name(o));
            std::string detail = comma_list({modules_key(o.commit).empty() ? std::string() : o.commit, "from " + source_title(f), o.access == "public" ? std::string() : "class " + o.access + ", number " + std::to_string(o.sequence), mib_text(o.size)});
            if (o.installed) detail += ", installed";
            else if (o.newer) detail += ", newer";
            add_child(text, "Label", "available-detail-" + i, "hub-engine-detail", detail);
            if (!o.installed)
                add_child(row, "Button", "available-install-" + i, "hub-button", "Install").on_click = [this, commit = o.commit, feed = f.name](ui::Element&) { install_offer(commit, feed); };
        }
    std::string line;
    if (available_.feeds.empty()) line = "No source is set up. Add Source takes a folder, a web address or an access file.";
    else if (!feeds_read_) line = "Check for updates shows the versions you can install.";
    else if (n == 0) line = "There is no version for this system yet.";
    if (ui::Element* e = doc.find("engines-available-line")) {
        e->set_text(line);
        e->toggle_class("hidden", line.empty());
    }
    if (ui::Element* e = doc.find("engines-update")) {
        const bool offer = feeds_read_ && available_.has_update;
        e->toggle_class("hidden", !offer);
        const std::string text = offer ? "Update to " + engine_name(available_.update) : std::string();
        if (offer) e->set_text(text);
        e->set_attribute("tooltip", text);  // a narrow window shortens the words
    }
    main_window().dirty = true;
}

void HubApp::build_feed_rows() {
    ui::Document& doc = document();
    ui::Element* list = doc.find("engines-feeds");
    if (list == nullptr) return;
    list->clear_children();
    for (std::size_t i = 0; i < available_.feeds.size(); ++i) {
        const FeedRow& f = available_.feeds[i];
        const std::string n = std::to_string(i);
        ui::Element& row = add_child(*list, "VisualElement", "feed-row-" + n, f.read && !f.reachable ? "hub-engine-row unreachable" : "hub-engine-row", {});
        ui::Element& text = add_child(row, "VisualElement", {}, "hub-engine-text", {});
        std::string where = f.location;
        if (!f.open_source && !f.token_file.empty()) where += ", token file " + f.token_file;
        if (!f.pin.empty()) where += ", pinned";
        add_child(text, "Label", "feed-name-" + n, "hub-engine-name", source_title(f));
        add_child(text, "Label", "feed-detail-" + n, "hub-engine-detail", where);
        std::string state = "not checked yet";
        if (f.read) state = f.reachable ? plural(f.offers.size(), "engine", "engines") + " for this system" : feed_state(f);
        add_child(text, "Label", "feed-state-" + n, "hub-engine-detail wrap", state);
        add_child(row, "Button", "feed-remove-" + n, "hub-button", "Remove").on_click = [this, name = f.name](ui::Element&) { remove_feed_row(name); };
    }
    if (ui::Element* e = doc.find("engines-feeds-line")) {
        e->set_text(available_.feeds.empty() ? "Without a source JAGE Hub downloads nothing." : "");
        e->toggle_class("hidden", !available_.feeds.empty());
    }
    if (ui::Element* e = doc.find("feeds-public"))
        e->toggle_class("hidden", !public_source().there() || std::ranges::any_of(available_.feeds, [](const FeedRow& f) { return f.open_source || f.location == public_source().location; }));
    main_window().dirty = true;
}

void HubApp::check_feeds() {
    if (feeds_op_ != 0) return;
    std::vector<FeedRow> feeds;
    std::string error;
    if (!configured_feeds(options_.home, feeds, error)) {
        set_line("engines-status", error, true);
        return;
    }
    if (feeds.empty()) {
        set_line("engines-status", "No source is set up: nothing is read.", false);
        return;
    }
    const auto done = [this](const platform::OperationState& st) {
        feeds_op_ = 0;
        if (st.stage == platform::OperationState::Stage::Cancelled) {
            set_line("engines-status", "The check for updates was cancelled.", false);
            start_.wanted = false;
            return;
        }
        Available a;
        if (st.stage != platform::OperationState::Stage::Succeeded || !available_from_json(st.result, a)) {
            set_line("engines-status", st.error.empty() ? "The sources could not be read: hub.log says why." : clean_line(st.error, 2000), true);
            start_list_read(false);
            return;
        }
        available_ = std::move(a);
        feeds_read_ = true;
        settle_available(available_, installed_of(engine_rows_));
        for (const FeedRow& f : available_.feeds)
            if (f.read && !f.reachable) core::emit(core::Severity::Warning, "hub", "feed " + f.name + ": " + f.error);
        build_feed_rows();
        build_available_rows();
        start_list_read(true);
    };
    if (!start_operation("Check for updates", {"engine", "list", "--feeds"}, "feeds", done, "engines-status")) return;
    if (!watched_.empty()) feeds_op_ = watched_.back().id;
}

void HubApp::check_feeds_at_start() {
    if (!options_.reads_feeds || batch_run() || !hub::check_feeds(read_settings(options_.state))) return;
    std::vector<FeedRow> feeds;
    std::string error;
    if (configured_feeds(options_.home, feeds, error) && !feeds.empty()) check_feeds();
}

void HubApp::read_feeds_on_open() {
    if (!options_.reads_feeds || batch_run() || feeds_op_ != 0) return;
    std::vector<FeedRow> feeds;
    std::string error;
    if (configured_feeds(options_.home, feeds, error) && !feeds.empty()) check_feeds();
}

void HubApp::engine_action(std::string_view action, const std::string& commit) {
    const EngineRow* row = nullptr;
    for (const EngineRow& r : engine_rows_)
        if (r.commit() == commit) row = &r;
    const std::string name = row != nullptr ? engine_name(*row) : engine_name({}, commit);
    if (action == "use") {
        start_operation("Use engine " + name, {"engine", "use", commit}, "engine", [this, name](const platform::OperationState& st) {
            engine_done(st, "The switch to engine " + name);
            if (st.stage == platform::OperationState::Stage::Succeeded) set_line("engines-status", "Engine " + name + " is current.", false);
        }, "engines-status");
        return;
    }
    if (action == "verify") {
        start_operation("Verify engine " + name, {"engine", "verify", commit}, "engine", [this, name](const platform::OperationState& st) {
            engine_done(st, "The check of engine " + name);
            if (st.stage != platform::OperationState::Stage::Succeeded) return;
            std::vector<std::string> lines;
            if (const j::Value* mm = st.result.find("mismatches"); mm != nullptr && mm->type() == j::Type::Array)
                for (const j::Value& m : mm->as_array())
                    if (m.type() == j::Type::String) lines.push_back(clean_line(m.as_string(), 2000));
            std::string text = lines.empty() ? "Engine " + name + " verifies: every file matches its signed manifest." :
                                               "Engine " + name + " does not verify: " + std::to_string(lines.size()) + (lines.size() == 1 ? " file differs." : " files differ.");
            if (const j::Value* c = st.result.find("contract"); c != nullptr && c->type() == j::Type::Object) {
                const std::string line = member_text(*c, "line");
                text += line.empty() ? " Its start check reads contract " + member_number(*c, "major") + "." + member_number(*c, "minor") + "." : " Its start check reads: " + line + ".";
            }
            show_box(text, lines, "Close", false, {});
        }, "engines-status");
        return;
    }
    if (action == "remove") {
        // an editor a Hub process started from it runs: the console's engine remove refuses as well, this says it before the box
        if (const std::vector<EditorRecord> running = running_editors(options_.state, commit); !running.empty()) {
            set_line("engines-status", "Engine " + name + " runs the editor of " + clean_line(running.front().project, 400) + " (process " + std::to_string(running.front().pid) +
                                           "): close that editor, then remove the engine.", true);
            return;
        }
        const bool current = row != nullptr && row->engine.current;
        show_box("Remove engine " + name + "? Its folder is deleted; a project that records it asks for another engine when it opens." +
                     (current ? " It is the current engine: none is current after it until Use picks one." : ""),
                 {}, "Remove", true, [this, name, commit] {
            start_operation("Remove engine " + name, {"engine", "remove", commit}, "engine", [this, name](const platform::OperationState& st) {
                engine_done(st, "The removal of engine " + name);
                if (st.stage == platform::OperationState::Stage::Succeeded) set_line("engines-status", "Removed engine " + name + ".", false);
            }, "engines-status");
        });
    }
}

void HubApp::engine_done(const platform::OperationState& st, std::string_view what) {
    engines_dirty_ = true;
    rows_dirty_ = true;
    // the New project page offers the installed engines: it reads them again when it is shown
    new_.dirty = true;
    if (st.stage == platform::OperationState::Stage::Cancelled) set_line("engines-status", std::string(what) + " was cancelled.", false);
    else if (st.stage == platform::OperationState::Stage::Failed) set_line("engines-status", st.error.empty() ? std::string(what) + " failed: hub.log says why." : plain_refusal(what, st.error, "The download server"), true);
}

void HubApp::install_offer(const std::string& commit, const std::string& feed) {
    const EngineRow* current = nullptr;
    for (const EngineRow& r : engine_rows_)
        if (r.engine.current) current = &r;
    if (current == nullptr || standing(current->handshake) != Standing::Speaks) {
        start_engine_install(commit, feed, {});
        return;
    }
    // the platforms installed for the current engine, asked of it; a box offers their export packages for the new one
    set_line("engines-status", "Asking engine " + engine_name(*current) + " for its platforms ...", false);
    struct Asked {
        std::vector<std::string> platforms;
        std::string why;
        bool ok = false;
    };
    auto asked = std::make_shared<Asked>();
    const std::string current_name = engine_name(*current);
    background_.run([asked, state = options_.state, home = options_.home, row = *current] { asked->ok = installed_platforms(state, home, row, asked->platforms, asked->why); },
                    [this, asked, commit, feed, current_name] {
                        const auto platforms = &asked->platforms;
                        set_line("engines-status", "", false);
                        if (platforms->empty()) {
                            start_engine_install(commit, feed, {});
                            // the install goes on without export packages; the line says why none were offered
                            if (!asked->ok)
                                set_line("engines-status", "Engine " + current_name + " did not name its platforms (" + window_sentence(asked->why) +
                                                               "): engine " + engine_name({}, commit) + " is installed without export packages.", true);
                            return;
                        }
                        show_box("Install the export packages of these platforms for engine " + engine_name({}, commit) + " too:", {}, "Install", true, [this, commit, feed] {
                            std::vector<std::string> chosen;
                            for (const ui::Element* t : document().query(".hub-box-platform"))
                                if (t->checked()) chosen.push_back(t->text());
                            start_engine_install(commit, feed, chosen);
                        });
                        if (ui::Element* view = document().find("box-list"))
                            for (const std::string& p : *platforms) add_child(scroll_content(*view), "Toggle", "box-platform-" + p, "hub-toggle hub-box-platform", p).set_checked(true);
                    });
}

void HubApp::install_engine_file() {
    platform::FileDialogDesc desc;
    desc.title = "Install a JAGE engine archive";
    const platform::FileFilter filters[] = {{"JAGE engine archive", "jageexport"}};
    desc.filters = filters;
    ask_path(desc, false, [this](const std::string& file) { install_engine_from(file); });
}

void HubApp::install_engine_from(const std::string& file) {
    const std::string name(platform::file_name(file));
    if (first_start()) {
        start_file(file);
        return;
    }
    start_operation("Install engine from " + name, {"engine", "install", "--file", file}, "engine", [this, name](const platform::OperationState& st) {
        if (st.stage == platform::OperationState::Stage::Cancelled) {
            engines_dirty_ = true;
            new_.dirty = true;
            set_line("engines-status", "The install from " + name + " was cancelled: nothing was installed.", false);
            return;
        }
        engine_done(st, "The install from " + name);
        if (const std::string plain = st.stage == platform::OperationState::Stage::Failed ? plain_words_of_file(trouble_of(st.error)) : std::string(); !plain.empty())
            set_line("engines-status", plain, true);
        if (st.stage == platform::OperationState::Stage::Succeeded)
            set_line("engines-status", "Installed engine " + engine_name(member_text(st.result, "version"), member_text(st.result, "commit")) + " from " + name + ".", false);
    }, "engines-status");
}

void HubApp::start_engine_install(const std::string& commit, const std::string& feed, const std::vector<std::string>& platforms) {
    std::vector<std::string> args = {"engine", "install", "--commit", commit, "--feed", feed};
    for (const std::string& p : platforms) {
        args.emplace_back("--platform");
        args.push_back(p);
    }
    start_operation("Install engine " + engine_name({}, commit), std::move(args), "engine", [this, commit](const platform::OperationState& st) {
        if (st.stage == platform::OperationState::Stage::Cancelled) {
            engines_dirty_ = true;
            new_.dirty = true;
            set_line("engines-status", "The install of engine " + engine_name({}, commit) + " was cancelled: nothing was installed.", false);
            return;
        }
        engine_done(st, "The install of engine " + engine_name({}, commit));
        if (st.stage != platform::OperationState::Stage::Succeeded) return;
        std::string text = "Installed engine " + engine_name(member_text(st.result, "version"), commit) + ".";
        if (const j::Value* steps = st.result.find("platforms"); steps != nullptr && steps->type() == j::Type::Array)
            for (const j::Value& s : steps->as_array()) {
                const std::string detail = member_text(s, "detail");
                text += " Export package " + clean_word(member_text(s, "platform")) + ": " + clean_word(member_text(s, "state")) + (detail.empty() ? "." : " (" + detail + ").");
            }
        set_line("engines-status", text, false);
    }, "engines-status");
}

void HubApp::show_box(std::string_view text, const std::vector<std::string>& lines, std::string_view ok, bool cancel, std::function<void()> on_ok) {
    ui::Document& doc = document();
    box_ok_ = std::move(on_ok);
    box_other_ = {};
    if (ui::Element* e = doc.find("box-other")) e->add_class("hidden");
    box_open_ = true;
    if (ui::Element* e = doc.find("box-text")) e->set_text(clean_line(text, 2000));
    if (ui::Element* view = doc.find("box-list")) {
        ui::Element* list = &scroll_content(*view);
        list->clear_children();
        for (std::size_t i = 0; i < lines.size(); ++i) add_child(*list, "Label", "box-line-" + std::to_string(i), "hub-box-line", lines[i]);
    }
    if (ui::Element* e = doc.find("box-ok")) e->set_text(ok);
    if (ui::Element* e = doc.find("box-cancel")) e->toggle_class("hidden", !cancel);
    if (ui::Element* e = doc.find("box-scrim")) e->remove_class("hidden");
    focus_when_shown(cancel ? "box-cancel" : "box-ok");
}

void HubApp::close_box() {
    box_open_ = false;
    box_ok_ = {};
    box_other_ = {};
    if (ui::Element* e = document().find("box-other")) e->add_class("hidden");
    if (uninstalled_) host_.request_quit();
    if (ui::Element* e = document().find("box-scrim")) e->add_class("hidden");
    main_window().dirty = true;
}

void HubApp::show_feed_dialog() {
    ui::Document& doc = document();
    feed_dialog_open_ = true;
    feed_token_file_.clear();
    for (const char* field : {"feed-name", "feed-location", "feed-pin"})
        if (ui::Element* e = doc.find(field)) e->set_text({});
    if (ui::Element* e = doc.find("feed-token-text")) e->set_text("none");
    set_line("feed-line", "", false);
    if (ui::Element* e = doc.find("feed-scrim")) e->remove_class("hidden");
    focus_when_shown("feed-access");
}

void HubApp::close_feed_dialog() {
    feed_dialog_open_ = false;
    if (ui::Element* e = document().find("feed-scrim")) e->add_class("hidden");
    main_window().dirty = true;
}

void HubApp::feed_added(bool ok, const std::string& sentence) {
    if (!ok) {
        set_line("feed-line", window_sentence(sentence), true);
        return;
    }
    close_feed_dialog();
    set_line("engines-status", sentence, false);
    feeds_read_ = false;
    rows_dirty_ = true;
    refresh_engines();
    // the person named the feed: it is read at once
    check_feeds();
}

void HubApp::remove_feed_row(const std::string& name) {
    std::string title = name;
    for (const FeedRow& f : available_.feeds)
        if (f.name == name) title = source_title(f);
    show_box("Remove the source " + title + "? Its engines stay installed.", {}, "Remove", true, [this, name, title] {
        auto result = std::make_shared<std::pair<bool, std::string>>();
        background_.run([result, state = options_.state, home = options_.home, name] { result->first = remove_configured_feed(state, home, name, result->second); },
                        [this, result, name, title] {
                            if (!result->first) {
                                set_line("engines-status", result->second, true);
                                return;
                            }
                            set_line("engines-status", "Removed the source " + title + ".", false);
                            // what the other feeds offer stays; the removed one's rows go
                            std::erase_if(available_.feeds, [&](const FeedRow& f) { return f.name == name; });
                            if (feeds_read_) settle_available(available_, installed_of(engine_rows_));
                            build_feed_rows();
                            build_available_rows();
                            refresh_projects();
                        });
    });
}

}  // namespace jage::hub
