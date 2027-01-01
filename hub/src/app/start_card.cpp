// The first start on the Engines page (docs/development.md "The first start"): one button that installs the newest engine of the public source, its progress,
// the way on after a stop or a failure, then New project.
#include <algorithm>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app/elements.hpp"
#include "app/hub_app.hpp"
#include "engine_client.hpp"
#include "engines.hpp"
#include "first_install.hpp"
#include "plain_words.hpp"
#include "platforms.hpp"
#include "public_source.hpp"
#include "jage/core/diagnostics.hpp"
#include "jage/core/version.hpp"
#include "jage/platform/dialog.hpp"
#include "jage/platform/file.hpp"
#include "jage/platform/time.hpp"

namespace jage::hub {

namespace {

namespace j = core::json;
using Stage = platform::OperationState::Stage;

constexpr std::int64_t kStepThrottleNs = 100'000'000;
constexpr std::string_view kServer = "The JAGE download server";

std::string this_computer() {
    const std::string_view system = core::build_platform();
    if (system.starts_with("macos")) return "Mac";
    if (system.starts_with("windows")) return "Windows";
    if (system.starts_with("linux")) return "Linux";
    return std::string(system);
}

// the engine's own step names in the words of the card
std::string step_words(const platform::OperationProgress& p, const std::string& name) {
    if (p.step.starts_with("download ")) return "Downloading " + name + (p.total > 0 ? ": " + progress_text(static_cast<std::int64_t>(p.done), static_cast<std::int64_t>(p.total)) : " ...");
    if (p.step.starts_with("verify ")) return "Checking the signature ...";
    if (p.step.starts_with("install ")) return "Unpacking ...";
    if (p.step.starts_with("start check")) return "Starting it once to check it ...";
    return "Installing " + name + " ...";
}

bool starts(const j::Value& result) {
    const j::Value* contract = result.type() == j::Type::Object ? result.find("contract") : nullptr;
    const j::Value* reading = contract != nullptr && contract->type() == j::Type::Object ? contract->find("reading") : nullptr;
    return reading == nullptr || reading->type() != j::Type::String || reading->as_string() != reading_name(Reading::DoesNotStart);
}

}  // namespace

std::string HubApp::plain_refusal(std::string_view what, std::string_view sentence, std::string_view server) {
    const Trouble t = trouble_of(sentence);
    if (t == Trouble::None) return window_sentence(sentence);
    core::emit(core::Severity::Warning, "hub", std::string(what) + ": " + clean_line(sentence, 2000));
    return plain_words(t, server.empty() ? kServer : server);
}

bool HubApp::first_start() const {
    if (install_page()) return false;
    if (start_.op != 0 || start_.ready) return true;
    return engines_.empty() && engine_problems_.empty() && available_.feeds.size() == 1 && available_.feeds.front().open_source;
}

const Offer* HubApp::newest_public() const {
    if (!feeds_read_) return nullptr;
    for (const FeedRow& f : available_.feeds) {
        if (!f.open_source) continue;
        // newest first; an engine with modules is a team's choice, never the first one
        for (const Offer& o : f.offers)
            if (!o.installed && modules_key(o.commit).empty()) return &o;
    }
    return nullptr;
}

void HubApp::measure_partial() {
    start_.have = 0;
    const Offer* o = newest_public();
    std::vector<platform::FileInfo> files;
    if (o == nullptr || o->file.empty() || !platform::list_directory(platform::join(options_.home, "downloads"), files)) return;
    const std::string tail = "-" + o->file + ".partial";
    for (const platform::FileInfo& f : files)
        if (!f.directory && f.name.ends_with(tail) && f.size < o->size) start_.have = std::max(start_.have, f.size);
}

void HubApp::wire_start() {
    ui::Document& doc = document();
    if (ui::Element* e = doc.find("start-go")) e->on_click = [this](ui::Element&) { press_start(); };
    if (ui::Element* e = doc.find("start-cancel")) e->on_click = [this](ui::Element&) { if (start_.op != 0) (void)ops_.cancel(start_.op); };
    if (ui::Element* e = doc.find("start-file")) e->on_click = [this](ui::Element&) { install_engine_file(); };
    if (ui::Element* e = doc.find("start-feed")) e->on_click = [this](ui::Element&) { show_feed_dialog(); };
    if (ui::Element* e = doc.find("feeds-public")) {
        e->on_click = [this](ui::Element&) {
            std::string error;
            if (!add_public_source(options_.state, options_.home, error)) {
                set_line("engines-status", error, true);
                return;
            }
            feeds_read_ = false;
            rows_dirty_ = true;
            refresh_engines();
            check_feeds();
        };
    }
}

void HubApp::press_start() {
    if (start_.ready) {
        start_.ready = false;
        show_page("new-project");
        return;
    }
    if (start_.op != 0 || start_.wanted) return;
    // after a failure the list is read again: the server may offer another version by now
    if (const Offer* o = newest_public(); o != nullptr && (start_.trouble.empty() || start_.have > 0)) {
        start_newest(*o);
        return;
    }
    start_.trouble.clear();
    start_.wanted = true;
    if (feeds_op_ == 0) check_feeds();
    if (feeds_op_ != 0) return;
    start_.wanted = false;
    if (const ui::Element* e = document().find("engines-status")) start_.trouble = e->text();
}

void HubApp::start_newest(const Offer& o) {
    std::string feed;
    for (const FeedRow& f : available_.feeds)
        if (f.open_source) feed = f.name;
    const std::string commit = o.commit;
    start_.name = "JAGE " + o.version;
    start_.trouble.clear();
    run_start_operation("Install " + start_.name, {"engine", "install", "--commit", commit, "--feed", feed, "--use"}, false);
}

void HubApp::start_file(const std::string& file) {
    start_.name = std::string(platform::file_name(file));
    start_.trouble.clear();
    run_start_operation("Install " + start_.name, {"engine", "install", "--file", file, "--use"}, true);
}

void HubApp::run_start_operation(std::string title, std::vector<std::string> args, bool from_file) {
    const bool started = start_operation(std::move(title), std::move(args), "engine", [this, from_file](const platform::OperationState& st) {
        start_.op = 0;
        engine_done(st, "The install of " + start_.name);
        measure_partial();
        if (st.stage == Stage::Failed) {
            const std::string file_words = from_file ? plain_words_of_file(trouble_of(st.error)) : std::string();
            if (!file_words.empty()) core::emit(core::Severity::Warning, "hub", "install from a file: " + clean_line(st.error, 2000));
            start_.trouble = !file_words.empty() ? file_words : st.error.empty() ? "The install failed: hub.log says why." : plain_refusal("install", st.error, {});
        }
        if (st.stage != Stage::Succeeded) return;
        // an engine that does not start keeps its row with the reason
        start_.ready = starts(st.result);
        set_line("engines-status", start_.ready ? "" : start_.name + " is installed and does not start on this computer: its row below says why.", !start_.ready);
    }, "engines-status");
    if (started) start_.op = watched_.back().id;
    else if (const ui::Element* e = document().find("engines-status")) start_.trouble = e->text();
}

void HubApp::start_list_read(bool ok) {
    const bool go = std::exchange(start_.wanted, false);
    if (!first_start() || start_.op != 0) return;
    start_.trouble.clear();
    if (!ok) {
        if (const ui::Element* e = document().find("engines-status")) start_.trouble = e->text();
        return;
    }
    const FeedRow& f = available_.feeds.front();
    if (!f.reachable) {
        start_.trouble = plain_refusal("read the public source", f.error, {});
        return;
    }
    const Offer* o = newest_public();
    if (o == nullptr) {
        start_.trouble = std::string(kServer) + " has no JAGE for " + this_computer() + " at the moment. Install from a file, or try again in an hour.";
        return;
    }
    measure_partial();
    if (go) start_newest(*o);
}

bool HubApp::start_shows(std::uint64_t operation) const { return start_.shown.on && page_ == "engines" && (operation == start_.op || operation == feeds_op_); }

StartCard HubApp::start_card() const {
    StartCard c;
    c.on = first_start();
    if (!c.on) return c;
    if (start_.op != 0) {
        c.running = true;
        c.title = "Installing JAGE";
        c.text = "You can go on using your computer while it installs.";
        platform::OperationProgress p;
        if (ops_.progress(start_.op, p)) {
            c.step = step_words(p, start_.name);
            // the steps after the download count nothing: the bar stays full
            c.bar = p.total > 0 ? 100.0 * static_cast<double>(p.done) / static_cast<double>(p.total) : p.step.empty() || p.step.starts_with("download ") ? 0.0 : 100.0;
        }
        return c;
    }
    if (start_.ready) {
        c.ready = true;
        c.title = "JAGE is ready";
        c.text = "Make your first game: pick a template, give it a name, then press Play in the editor.";
        c.button = "New project";
        c.facts = start_.note;
        return c;
    }
    c.title = "Welcome to JAGE";
    c.text = "JAGE is a game engine. Install it, pick a template, press Play.";
    c.trouble = start_.trouble;
    c.button = start_.have > 0 ? "Go on" : start_.trouble.empty() ? "Install JAGE" : "Try again";
    c.wait = start_.wanted;
    const Offer* o = newest_public();
    if (start_.have > 0 && o != nullptr) c.facts = progress_text(static_cast<std::int64_t>(start_.have), static_cast<std::int64_t>(o->size)) + " are here already.";
    else if (feeds_op_ != 0) c.facts = "Looking for the newest version ...";
    else if (o != nullptr) c.facts = "Version " + o->version + " for " + this_computer() + ", " + size_text(static_cast<std::int64_t>(o->size)) + " to download.";
    if (!start_.note.empty() && c.trouble.empty()) c.facts += (c.facts.empty() ? "" : " ") + start_.note;
    return c;
}

void HubApp::sync_start() {
    StartCard c = start_card();
    start_.pending = false;
    if (c == start_.shown) return;
    StartCard moved = start_.shown;
    moved.step = c.step;
    moved.bar = c.bar;
    const std::int64_t now = platform::monotonic_ns();
    if (moved == c && now - start_.drawn_ns < kStepThrottleNs) {
        start_.pending = true;
        return;
    }
    ui::Document& doc = document();
    const bool turned = c.on != start_.shown.on, fresh = c.button != start_.shown.button || turned;
    for (const char* id : {"engines-head", "engines-body"})
        if (ui::Element* e = doc.find(id)) e->toggle_class("hidden", c.on);
    if (ui::Element* e = doc.find("engines-start")) e->toggle_class("hidden", !c.on);
    const auto label = [&](const char* id, const std::string& text, bool shown) {
        ui::Element* e = doc.find(id);
        if (e == nullptr) return;
        e->set_text(text);
        e->toggle_class("hidden", !shown || text.empty());
    };
    label("start-title", c.title, true);
    label("start-text", c.text, true);
    label("start-trouble", c.trouble, true);
    label("start-step", c.step, c.running);
    label("start-facts", c.facts, !c.running);
    if (ui::Element* e = doc.find("start-progress")) {
        e->set_value(c.bar);
        e->toggle_class("hidden", !c.running);
    }
    if (ui::Element* e = doc.find("start-cancel")) e->toggle_class("hidden", !c.running);
    if (ui::Element* e = doc.find("start-links")) e->toggle_class("hidden", c.running || c.ready);
    if (ui::Element* e = doc.find("start-go")) {
        e->set_text(c.button);
        e->toggle_class("hidden", c.running);
        e->set_enabled(!c.wait);
        if (c.on && fresh && !c.running && !c.wait && page_ == "engines" && !feed_dialog_open_ && !box_open_) doc.focus(e);
    }
    start_.shown = std::move(c);
    start_.drawn_ns = now;
    if (turned) build_status();
    main_window().dirty = true;
}

}  // namespace jage::hub
