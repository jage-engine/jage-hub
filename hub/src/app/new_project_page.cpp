// The New project page: the engine, its gallery with pictures, the name and the location checked live, Create.
#include <algorithm>
#include <cctype>
#include <cmath>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app/elements.hpp"
#include "app/look.hpp"
#include "app/hub_app.hpp"
#include "manual.hpp"
#include "settings.hpp"
#include "jage/core/diagnostics.hpp"
#include "jage/platform/dialog.hpp"
#include "jage/platform/file.hpp"
#include "jage/platform/time.hpp"
#include "state.hpp"

namespace jage::hub {

namespace {

namespace j = core::json;

constexpr std::int64_t kCheckDelayNs = 300'000'000;
constexpr std::int64_t kCheckingNs = 2'000'000'000;
// the engine's rule for a name (jage new), said before a name is there; the check refuses with the engine's own sentence
constexpr std::string_view kNameRule = "A project name is up to 64 letters (A to Z), digits and underscores, starts with a letter and has no spaces.";
// pictures decoded at once: each holds up to a few hundred MB while it decodes
constexpr std::size_t kPictureLoaders = 2;

std::string engine_title(const InstalledEngineRef& e) { return choice_word(engine_choice_text(e.version, e.commit, e.modules)); }

#if defined(__APPLE__)
constexpr std::string_view kShowFolder = "Show in Finder";
#elif defined(_WIN32)
constexpr std::string_view kShowFolder = "Show in Explorer";
#else
constexpr std::string_view kShowFolder = "Show in Files";
#endif

// Why an installed engine is not in the choice, from its handshake.
std::string left_out_line(const InstalledEngineRef& e, const Handshake& h) {
    std::string text = "Engine " + engine_name(e.version, e.commit, e.modules) + ": " + standing_text(h);
    if (standing(h) == Standing::BeforeHub) text += ", New project " + needs_engine("contract");
    if (standing(h) == Standing::DoesNotStart && !h.why.empty()) text += " (" + clean_line(h.why, 400) + ")";
    return text + ".";
}

// What a template needs beyond the desktop, as its card says it: the module of each platform and its state on the chosen engine.
std::string needs_text(const TemplateCard& t, const std::vector<ModuleRow>& modules, bool& missing) {
    missing = false;
    std::string text;
    for (const std::string& p : t.platforms) {
        const auto m = std::find_if(modules.begin(), modules.end(), [&](const ModuleRow& r) { return r.platform == p; });
        const bool ready = m != modules.end() && m->state == "ready";
        missing = missing || !ready;
        text += (text.empty() ? "" : "; ") + (ready ? display_of(p) + " module ready" : "needs the " + display_of(p) + " module");
    }
    return text;
}

// Where New project proposes a project: the location of the last Create, else JAGE Projects in the home.
std::string new_project_location(const j::Value& settings) {
    const j::Value* m = settings.type() == j::Type::Object ? settings.find("new_location") : nullptr;
    if (m != nullptr && m->type() == j::Type::String && location_form(m->as_string()) == LocationForm::Full) return m->as_string();
    return default_location();
}

}  // namespace

void HubApp::wire_new_project() {
    ui::Document& doc = document();
    if (ui::Element* e = doc.find("new-engine")) {
        e->on_change = [this](ui::Element& dropdown) {
            if (dropdown.selected_index() < new_.offered.size()) set_new_engine(new_.offered[dropdown.selected_index()].commit);
        };
    }
    if (ui::Element* e = doc.find("new-name")) {
        e->on_text_changed = [this](ui::Element& field) {
            new_.name = std::string(field.text());
            new_form_changed();
        };
    }
    if (ui::Element* e = doc.find("new-location")) {
        e->on_text_changed = [this](ui::Element& field) {
            set_new_location(std::string(field.text()));
            new_form_changed();
        };
    }
    if (ui::Element* e = doc.find("new-browse")) {
        e->on_click = [this](ui::Element&) {
            if (new_.writing) return;
            platform::FileDialogDesc desc;
            desc.title = "Choose where the project goes";
            desc.directory = new_.location;
            ask_path(desc, true, [this](const std::string& folder) {
                set_new_location(folder);
                if (ui::Element* f = document().find("new-location")) f->set_text(folder);
                new_form_changed();
            });
        };
    }
    if (ui::Element* e = doc.find("new-create")) e->on_click = [this](ui::Element&) { create_new_project(); };
    if (ui::Element* e = doc.find("new-show")) {
        e->set_text(kShowFolder);
        e->on_click = [this](ui::Element&) {
            // the deepest folder of the target that is there: a run ended early may not have made the project's own
            std::string folder = new_.incomplete_folder;
            while (!folder.empty() && !platform::is_directory(folder)) {
                const std::string parent(platform::parent_path(folder));
                folder = parent == folder ? std::string() : parent;
            }
            if (!folder.empty()) show_folder(folder, "new-line");
        };
    }
}

void HubApp::set_new_location(std::string text) {
    new_.location = std::move(text);
    (void)resolve_location(new_.location, person_home(), new_.target_location, new_.location_refusal);
}

void HubApp::set_new_engine(std::string_view commit) {
    const std::vector<InstalledEngineRef> engines = installed_engines(options_.home);
    const InstalledEngineRef* e = find_engine(engines, commit);
    if (e == nullptr) return;
    new_.chosen = e->commit;
    if (e->commit == new_.engine) return;
    cancel_new_reads();
    new_.engine = e->commit;
    new_.templates.clear();
    new_.modules.clear();
    new_.client.reset();
    new_.read_done = false;
    new_.has_answer = false;
    new_.dirty = true;
}

void HubApp::cancel_new_reads() {
    new_.read_stop->store(true);
    new_.read_stop = std::make_shared<std::atomic<bool>>(false);
    // what the stopped reads would bring is dropped; the page reads again when it is shown
    ++new_.generation;
    new_.reading = false;
    new_.gallery_started = false;
    // a picture not yet started waits for the page's next build
    for (const NewProjectView::PictureLoad& l : new_.picture_queue) std::erase(new_.pictures_asked, l.source);
    new_.picture_queue.clear();
}

void HubApp::new_line(std::string_view text, bool error, std::string_view folder) {
    new_.line = clean_line(text, 2000);
    new_.line_error = error;
    new_.incomplete_folder = std::string(folder);
    set_line("new-line", new_.line, error);
    if (ui::Element* e = document().find("new-show")) e->toggle_class("hidden", folder.empty());
}

void HubApp::refresh_new_project() {
    new_.dirty = false;
    // the reads of an earlier refresh end: their engines may be gone, and an engine that does not answer is not asked twice at once
    cancel_new_reads();
    if (new_.location.empty()) {
        set_new_location(new_project_location(read_settings(options_.state)));
        if (ui::Element* f = document().find("new-location")) f->set_text(new_.location);
    }
    const std::vector<InstalledEngineRef> engines = installed_engines(options_.home);
    const std::uint64_t generation = ++new_.generation;
    new_.known.clear();
    new_.gallery_started = false;
    new_.reading = !engines.empty();
    new_.read_done = engines.empty();
    if (engines.empty()) {
        // nothing to ask: the page settles in this frame and an idle window stays idle
        new_.offered.clear();
        new_.left_out.clear();
        new_.templates.clear();
        new_.client.reset();
        if (!new_.writing) new_line("No engine is installed: the Engines page installs one.", false);
        build_new_project();
        return;
    }
    if (!new_.writing) new_line("Reading the installed engines.", false);
    for (const InstalledEngineRef& e : engines) {
        new_.known.push_back(NewProjectView::Known{e, nullptr, false});
        auto client = std::make_shared<EngineClient>(EngineClient::program_of(options_.home, e.commit), options_.limits, run_directory(options_.state));
        background_.run(
            [client, state = options_.state, home = options_.home, commit = e.commit, stop = new_.read_stop] {
                if (!stop->load()) (void)client->handshake_cached(state, commit, EngineClient::manifest_sha256(home, commit), stop.get());
            },
            [this, client, generation, commit = e.commit] {
                if (generation != new_.generation) return;
                for (NewProjectView::Known& k : new_.known)
                    if (k.engine.commit == commit) {
                        k.client = client;
                        k.done = true;
                    }
                settle_new_engines();
            });
    }
    new_.rebuild = true;
}

void HubApp::settle_new_engines() {
    new_.offered.clear();
    new_.left_out.clear();
    for (const NewProjectView::Known& k : new_.known) {
        if (!k.done) continue;
        if (standing(k.client->known()) == Standing::Speaks) new_.offered.push_back(k.engine);
        else new_.left_out.push_back(left_out_line(k.engine, k.client->known()));
    }
    new_.rebuild = true;
    if (new_.gallery_started) return;
    // the engine asked, else the current one, else the newest: the first of them that speaks the contract, once the ones before it answered
    std::vector<const NewProjectView::Known*> order;
    const auto add = [&](const NewProjectView::Known* k) {
        if (k != nullptr && std::find(order.begin(), order.end(), k) == order.end()) order.push_back(k);
    };
    for (const NewProjectView::Known& k : new_.known)
        if (!new_.chosen.empty() && k.engine.commit == new_.chosen) add(&k);
    for (const NewProjectView::Known& k : new_.known)
        if (k.engine.current) add(&k);
    for (const NewProjectView::Known& k : new_.known) add(&k);
    for (const NewProjectView::Known* k : order) {
        if (!k->done) return;
        if (standing(k->client->known()) != Standing::Speaks) continue;
        read_new_gallery(k->engine, k->client);
        return;
    }
    // every engine answered and none speaks the contract
    new_.reading = false;
    new_.read_done = true;
    new_.client.reset();
    new_.engine.clear();
    new_.templates.clear();
    if (!new_.writing) new_line("No installed engine speaks the contract of this JAGE Hub: New project " + needs_engine("contract") + ".", false);
}

void HubApp::read_new_gallery(const InstalledEngineRef& engine, const std::shared_ptr<EngineClient>& client) {
    new_.gallery_started = true;
    new_.reading = true;
    new_.engine = engine.commit;
    new_.client = client;
    new_.folder = engine.folder;
    const std::uint64_t generation = new_.generation;
    struct Read {
        std::string gate;
        Answer templates, modules;
        std::vector<TemplateCard> cards;
        std::size_t more = 0;
        std::vector<ModuleRow> rows;
    };
    auto read = std::make_shared<Read>();
    background_.run(
        [read, client = *client, stop = new_.read_stop] {
            if (const Gate g = client.gate("templates"); !g.offered) {
                read->gate = g.sentence;
                return;
            }
            read->templates = client.query("templates", Params{}, stop.get());
            if (read->templates.ok()) read->cards = read_templates(read->templates.value, kPageTemplates, &read->more);
            if (client.gate("module.list").offered && read->templates.ok() && !stop->load()) read->modules = client.query("module.list", Params{}, stop.get());
            if (read->modules.ok()) read->rows = read_module_list(read->modules.value);
        },
        [this, read, generation, engine] {
            if (generation != new_.generation || engine.commit != new_.engine) return;
            new_.reading = false;
            new_.read_done = true;
            new_.gate = read->gate;
            new_.templates = std::move(read->cards);
            new_.templates_more = read->more;
            new_.modules = std::move(read->rows);
            new_.modules_read = read->modules.ok();
            if (std::none_of(new_.templates.begin(), new_.templates.end(), [&](const TemplateCard& t) { return t.id == new_.selected; }))
                new_.selected = new_.templates.empty() ? std::string() : new_.templates.front().id;
            const std::string name = "Engine " + engine_text(engine);
            const bool only_builtin = std::all_of(new_.templates.begin(), new_.templates.end(), [](const TemplateCard& t) { return t.builtin; });
            // while Create runs, the line says what it does
            if (!new_.writing) {
                if (!new_.gate.empty()) new_line(name + ": New project " + new_.gate + ".", false);
                else if (!read->templates.ok()) new_line(read->templates.sentence, true);
                else if (new_.templates.empty()) new_line(name + " names no template.", false);
                else if (only_builtin) new_line(name + ": this engine has no templates, only the empty project.", false);
                else if (new_.templates_more > 0)
                    new_line(name + " names " + std::to_string(new_.templates.size() + new_.templates_more) + " templates: the first " +
                                 std::to_string(new_.templates.size()) + " are shown.",
                             false);
                else new_line("", false);
            }
            // the engine changed or came back: its answer is asked at once
            new_.has_answer = false;
            new_.check_due = true;
            new_.changed_ns = now_ns() - kCheckDelayNs;
            new_.rebuild = true;
        });
}

void HubApp::build_new_project() {
    new_.rebuild = false;
    ui::Document& doc = document();
    if (ui::Element* choice = doc.find("new-engine")) {
        std::string choices;
        std::size_t selected = 0;
        for (std::size_t i = 0; i < new_.offered.size(); ++i) {
            if (!choices.empty()) choices += ",";
            choices += engine_title(new_.offered[i]);
            if (new_.offered[i].commit == new_.engine) selected = i;
        }
        choice->set_attribute("choices", choices);
        choice->set_selected_index(selected);
        choice->set_enabled(!new_.offered.empty() && !new_.writing);
        mark_current_choice(*choice, std::any_of(new_.offered.begin(), new_.offered.end(), [&](const InstalledEngineRef& e) { return e.commit == new_.engine && e.current; }));
    }
    if (ui::Element* list = doc.find("new-left-out")) {
        list->clear_children();
        for (std::size_t i = 0; i < new_.left_out.size(); ++i) add_child(*list, "Label", "new-left-out-" + std::to_string(i), "hub-detail", new_.left_out[i]);
    }
    ui::Element* gallery = doc.find("new-templates");
    if (gallery == nullptr) return;
    gallery->clear_children();
    build_template_filter();
    std::vector<std::pair<std::string, std::string>> pictures;  // the template's id and its checked file
    for (const TemplateCard& t : new_.templates) {
        if (!template_shown(t)) continue;
        ui::Element& card = add_child(*gallery, "Button", "template-card-" + t.id, t.id == new_.selected ? "hub-template-card selected" : "hub-template-card", {});
        std::string refusal;
        std::string file = t.thumbnail.empty() ? std::string() : checked_thumbnail(t.thumbnail, new_.folder, refusal);
        if (!refusal.empty() && std::find(new_.picture_refusals.begin(), new_.picture_refusals.end(), refusal) == new_.picture_refusals.end()) {
            new_.picture_refusals.push_back(refusal);
            core::emit(core::Severity::Warning, "hub", "new project: " + refusal);
        }
        if (std::find(new_.pictures_failed.begin(), new_.pictures_failed.end(), file) != new_.pictures_failed.end()) file.clear();
        ui::Element& thumb = add_child(card, "VisualElement", "template-picture-" + t.id, "hub-template-thumb", {});
        if (file.empty()) {
            // a template without a picture of its own gets one drawn from its categories
            ui::Element& art = add_child(thumb, "VisualElement", "template-thumb-" + t.id, "hub-thumb-fill hub-template-nothumb", {});
            art.on_paint = [kind = template_art(t)](ui::Element&, ui::DrawList& d, const ui::Rect& r) { paint_template_art(kind, d, r); };
            if (template_art(t) == "canvas") add_child(art, "Label", {}, "hub-thumb-caption", "Clean canvas \xC2\xB7 1 main scene");
        } else {
            add_child(thumb, "Image", "template-thumb-" + t.id, "hub-thumb-fill", {});
            pictures.emplace_back(t.id, file);
        }
        // drawn art gets the template's first two tags as its chip; a real picture keeps its own text readable
        if (file.empty() && template_art(t) != "canvas" && !t.tags.empty()) {
            std::string chip;
            for (std::size_t k = 0; k < t.tags.size() && k < 2; ++k) {
                if (k > 0) chip += " \xC2\xB7 ";
                for (const char c : t.tags[k]) chip += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            }
            ui::Element& hud = add_child(thumb, "VisualElement", "template-hud-" + t.id, "hub-thumb-hud", {});
            add_child(hud, "VisualElement", {}, "hub-thumb-hud-dot", {});
            add_child(hud, "Label", {}, "hub-thumb-hud-text", chip);
        }
        ui::Element& head = add_child(card, "VisualElement", {}, "hub-row", {});
        add_child(head, "Label", "template-title-" + t.id, "hub-template-title hub-grow", t.title);
        if (t.id == new_.selected) add_badge(head, "template-selected-" + t.id, "info", "Selected", false);
        add_child(card, "Label", "template-text-" + t.id, "hub-template-text", t.description);
        add_child(card, "VisualElement", {}, "hub-grow", {});
        ui::Element& foot = add_child(card, "VisualElement", {}, "hub-template-foot", {});
        // the tags give way to the badge on a narrow card
        ui::Element& tags = add_child(foot, "VisualElement", {}, "hub-template-tags", {});
        for (std::size_t k = 0; k < t.tags.size() && k < 3; ++k) add_child(tags, "Label", "template-tag-" + t.id + "-" + std::to_string(k), "hub-chip", t.tags[k]);
        bool missing = false;
        const std::string needs = needs_text(t, new_.modules, missing);
        if (missing) {
            // the first platform a template needs and this engine has not set up, as a way to the Platforms page
            std::string first;
            for (const std::string& p : t.platforms)
                if (first.empty() && std::none_of(new_.modules.begin(), new_.modules.end(), [&](const ModuleRow& m) { return m.platform == p && m.state == "ready"; })) first = p;
            ui::Element& b = add_child(foot, "Button", "template-platforms-" + t.id, "hub-badge warn", {});
            add_child(b, "Label", "template-needs-" + t.id, "hub-badge-text", display_of(first) + " tools \xE2\x86\x92").set_picking(false);
            b.set_attribute("tooltip", needs);
            b.on_click = [this](ui::Element&) {
                set_platforms_engine(new_.engine);
                show_page("platforms");
            };
        } else {
            add_badge(foot, "template-ready-" + t.id, "ok", "Ready");
        }
        card.on_click = [this, id = t.id](ui::Element&) { select_template(id); };
    }
    // the columns are set before the pictures take their size from the cards
    if (page_ == "new-project") {
        (void)doc.update();
        (void)fit_grid(*gallery, kTemplateMinWidth, kGridGap);
    }
    // the pictures are kept at the card's size in pixels: the laid-out box in points times the window's scale
    const float scale = main_window().dpi > 0 ? main_window().dpi : 1.0f;
    if (page_ == "new-project") new_.picture_scale = scale;
    if (page_ == "new-project" && !pictures.empty()) {
        (void)doc.update();
        for (const auto& [id, file] : pictures) {
            ui::Element* image = doc.find("template-thumb-" + id);
            if (image == nullptr) continue;
            const ui::Rect box = image->box().world;
            const auto px = [&](float points) { return static_cast<std::uint32_t>(std::lround(static_cast<double>(points) * static_cast<double>(scale))); };
            if (px(box.width) == 0 || px(box.height) == 0) continue;
            const std::string source = std::to_string(px(box.width)) + "x" + std::to_string(px(box.height)) + ":" + file;
            image->set_attribute("src", source);
            load_picture(source, file, px(box.width), px(box.height));
        }
    }
    update_new_form();
    main_window().dirty = true;
}

void HubApp::load_picture(const std::string& source, const std::string& file, std::uint32_t width, std::uint32_t height) {
    if (thumbnails_->has(source) || std::find(new_.pictures_asked.begin(), new_.pictures_asked.end(), source) != new_.pictures_asked.end()) return;
    new_.pictures_asked.push_back(source);
    new_.picture_queue.push_back(NewProjectView::PictureLoad{source, file, width, height});
    load_next_pictures();
}

void HubApp::load_next_pictures() {
    while (new_.pictures_loading < kPictureLoaders && !new_.picture_queue.empty()) {
        const NewProjectView::PictureLoad next = new_.picture_queue.front();
        new_.picture_queue.erase(new_.picture_queue.begin());
        ++new_.pictures_loading;
        auto loaded = std::make_shared<std::pair<Thumbnail, std::string>>();
        background_.run([loaded, next] { (void)load_thumbnail(next.file, next.width, next.height, loaded->first, loaded->second); },
                        [this, loaded, next] {
                            --new_.pictures_loading;
                            if (!loaded->second.empty()) {
                                core::emit(core::Severity::Warning, "hub", "new project: the template picture " + clean_line(loaded->second, 2000) + " is not shown");
                                new_.pictures_failed.push_back(next.file);
                                new_.rebuild = true;
                            } else {
                                thumbnails_->set(next.source, std::move(loaded->first));
                                main_window().dirty = true;
                            }
                            load_next_pictures();
                        });
    }
}

void HubApp::select_template(const std::string& id) {
    if (new_.writing || id == new_.selected) return;
    new_.selected = id;
    for (const TemplateCard& t : new_.templates)
        if (ui::Element* e = document().find("template-card-" + t.id)) e->toggle_class("selected", t.id == id);
    new_.rebuild = true;
    new_form_changed();
}

NewProjectView::Asked HubApp::new_asked() const {
    return NewProjectView::Asked{new_.engine, new_.selected, new_.name, project_target(new_.target_location, new_.name)};
}

void HubApp::new_form_changed() {
    new_.check_due = true;
    new_.changed_ns = now_ns();
    update_new_form();
}

bool HubApp::new_project_ready() const {
    const NewProjectView::Asked now = new_asked();
    return !new_.writing && !new_.reading && !new_.checking && !new_.check_due && new_.has_answer && new_.answered == now && new_.answer.ok &&
           new_.check_error.empty() && new_.client && new_.client->gate("new").offered && !now.folder.empty();
}

void HubApp::update_new_form() {
    ui::Document& doc = document();
    const NewProjectView::Asked now = new_asked();
    const bool current = new_.has_answer && new_.answered == now;
    std::string sentence;
    bool error = false;
    if (!new_.location_refusal.empty()) {
        sentence = new_.location_refusal + ".";
        error = true;
    } else if (new_.name.empty()) {
        sentence = kNameRule;
    } else if (new_.location.empty()) {
        // the field's placeholder asks for it
    } else if (!new_.check_error.empty()) {
        sentence = new_.check_error;
        error = true;
    } else if (new_.has_answer && !new_.answer.ok) {
        sentence = new_.answer.error;
        error = true;
    } else if (new_.has_answer) {
        sentence = "The engine starts the project there.";
    } else {
        sentence = kNameRule;
    }
    if (ui::Element* e = doc.find("new-check")) {
        e->set_text(sentence);
        e->toggle_class("hidden", sentence.empty());
        e->toggle_class("hub-line-error", error);
        // the last answer stays, dimmed, until the answer of what the fields hold now is in
        e->toggle_class("stale", !new_.name.empty() && !new_.target_location.empty() && !current);
    }
    new_.checking_shown = new_.checking && now_ns() - new_.check_started_ns >= kCheckingNs;
    if (ui::Element* e = doc.find("new-checking")) e->toggle_class("hidden", !new_.checking_shown);
    std::string chosen;
    for (const TemplateCard& t : new_.templates)
        if (t.id == new_.selected) chosen = t.title;
    std::string target = chosen.empty() ? std::string("Choose a template") : "Template: " + clean_line(chosen, 200);
    if (!now.folder.empty()) target += "  \xC2\xB7  Creates " + clean_line(now.folder, 2000) + " and opens it in the JAGE Editor";
    if (ui::Element* e = doc.find("new-target")) {
        e->set_text(target);
        e->set_attribute("tooltip", target);
    }
    if (ui::Element* e = doc.find("new-create")) e->set_enabled(new_project_ready());
    for (const char* id : {"new-name", "new-location", "new-browse"})
        if (ui::Element* e = doc.find(id)) e->set_enabled(!new_.writing);
    main_window().dirty = true;
}

void HubApp::poll_new_check() {
    const std::int64_t now = now_ns();
    if (new_.checking) {
        // "checking" shows once a run passes 2 s
        if (!new_.checking_shown && now - new_.check_started_ns >= kCheckingNs) update_new_form();
        return;
    }
    if (!new_.check_due || new_.writing || new_.reading || now - new_.changed_ns < kCheckDelayNs) return;
    new_.check_due = false;
    const NewProjectView::Asked asked = new_asked();
    // an empty field or no engine asks no engine: the page says what is missing
    if (asked.name.empty() || asked.folder.empty() || asked.template_id.empty() || !new_.client || !new_.client->gate("new.check").offered) {
        new_.has_answer = false;
        new_.check_error.clear();
        if (new_.client && !new_.client->gate("new.check").offered) new_.check_error = "New project " + new_.client->gate("new.check").sentence;
        update_new_form();
        return;
    }
    new_.checking = true;
    new_.check_started_ns = now;
    ++new_.checks_started;
    update_new_form();
    auto answer = std::make_shared<Answer>();
    Params p;
    p.name = asked.name;
    p.folder = asked.folder;
    p.template_id = asked.template_id;
    background_.run([answer, client = *new_.client, p, stop = new_.read_stop] { *answer = client.query("new.check", p, stop.get()); },
                    [this, answer, asked] {
                        new_.checking = false;
                        if (answer->failure == Failure::Cancelled || asked.engine != new_.engine) {
                            update_new_form();
                            return;
                        }
                        new_.answered = asked;
                        new_.has_answer = true;
                        new_.answer = answer->ok() ? read_new_check(answer->value) : NewCheck{};
                        new_.check_error = answer->ok() ? std::string() : answer->sentence;
                        update_new_form();
                    });
}

double HubApp::new_project_wait() const {
    if (page_ != "new-project") return -1;
    const double since = static_cast<double>(now_ns() - (new_.checking ? new_.check_started_ns : new_.changed_ns)) / 1e9;
    if (new_.checking) return new_.checking_shown ? -1 : std::max(0.0, 2.0 - since);
    if (new_.check_due && !new_.writing && !new_.reading) return std::max(0.0, 0.3 - since);
    return -1;
}

void HubApp::create_new_project() {
    if (!new_project_ready()) return;
    const NewProjectView::Asked asked = new_asked();
    const auto t = std::find_if(new_.templates.begin(), new_.templates.end(), [&](const TemplateCard& c) { return c.id == asked.template_id; });
    const std::string title = t != new_.templates.end() ? t->title : asked.template_id;
    new_.writing = true;
    new_.write_title = "Create " + clean_line(asked.name, 200);
    new_.started_at_ms = platform::wall_ns() / 1'000'000;
    new_line("Creating " + asked.name + " from the template " + title + " in " + asked.folder + " ...", false);
    if (!write_setting(options_.state, "new_location", j::Value(new_.target_location)))
        core::emit(core::Severity::Warning, "hub", "new project: the location is not kept for the next start");
    build_new_project();
    auto result = std::make_shared<CreateResult>();
    CreateRequest r;
    r.name = asked.name;
    r.folder = asked.folder;
    r.template_id = asked.template_id;
    r.engine = asked.engine;
    r.open = true;
    r.started_at_ms = new_.started_at_ms;
    // a write: it is never ended in the middle, the quit waits for it with the window hidden
    background_.run([result, state = options_.state, home = options_.home, r, limits = options_.limits] { *result = create_project(state, home, r, limits); },
                    [this, result, title] {
                        new_.writing = false;
                        new_.check_due = true;
                        new_.changed_ns = now_ns() - kCheckDelayNs;
                        new_.rebuild = true;
                        if (quit_asked_) show_quit_dialog(operation_running());
                        if (!result->ok) {
                            if (result->incomplete) new_line(result->refusal + ". " + incomplete_text(result->folder) + ".", true, result->folder);
                            else new_line(result->refusal, true);
                            return;
                        }
                        new_line("", false);
                        refresh_projects();
                        const std::string made = "Created " + result->name + " from the template " + title + " with engine " + engine_name(result->version, result->commit, modules_of(engines_, result->commit));
                        if (result->pid != 0) {
                            std::erase_if(editors_, [&](const Editor& e) { return e.folder == result->project; });
                            editors_.push_back(Editor{result->project, result->commit, result->pid});
                        }
                        show_page("projects");
                        // the rows were read above: the next frame keeps them and the line
                        rows_dirty_ = false;
                        (void)select_project(result->project);
                        if (result->pid != 0) set_line("projects-line", made + " and opened it in the editor.", false);
                        else set_line("projects-line", made + "; its editor did not start: " + result->open_refusal, true);
                    });
}

bool HubApp::template_shown(const TemplateCard& t) const {
    if (template_filter_ != "All") {
        const std::vector<std::string> cats = template_categories(t);
        if (std::find(cats.begin(), cats.end(), template_filter_) == cats.end()) return false;
    }
    std::string tags;
    for (const std::string& tag : t.tags) tags += tag + " ";
    return search_finds(template_search_, {t.title, t.description, tags});
}

void HubApp::build_template_filter() {
    ui::Document& doc = document();
    ui::Element* pills = doc.find("new-pills");
    if (pills == nullptr) return;
    pills->clear_children();
    if (ui::Element* bar = pills->parent()) bar->toggle_class("hidden", new_.templates.empty());
    std::vector<std::pair<std::string, std::size_t>> counts{{"All", new_.templates.size()}};
    for (const std::string& c : category_order()) {
        std::size_t n = 0;
        for (const TemplateCard& t : new_.templates) {
            const std::vector<std::string> cats = template_categories(t);
            n += std::find(cats.begin(), cats.end(), c) != cats.end() ? 1u : 0u;
        }
        if (n > 0) counts.emplace_back(c, n);
    }
    // a filter whose category the chosen engine does not offer falls back to All
    if (std::none_of(counts.begin(), counts.end(), [&](const auto& c) { return c.first == template_filter_; })) template_filter_ = "All";
    for (const auto& [id, n] : counts) {
        std::string word;
        for (const char ch : id) word += ch == ' ' || ch == '/' ? '-' : static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        ui::Element& b = add_child(*pills, "Button", "new-pill-" + word, template_filter_ == id ? "hub-pill selected" : "hub-pill", id + " (" + std::to_string(n) + ")");
        b.on_click = [this, id](ui::Element&) {
            if (template_filter_ == id) return;
            template_filter_ = id;
            // the selection follows the filter to its first template when the filter hides it
            const auto shown_card = [this](const TemplateCard& t) { return template_shown(t); };
            const auto selected = std::find_if(new_.templates.begin(), new_.templates.end(), [this](const TemplateCard& t) { return t.id == new_.selected; });
            const auto first = std::find_if(new_.templates.begin(), new_.templates.end(), shown_card);
            if ((selected == new_.templates.end() || !template_shown(*selected)) && first != new_.templates.end()) select_template(first->id);
            new_.rebuild = true;
        };
    }
    std::size_t shown = 0;
    for (const TemplateCard& t : new_.templates) shown += template_shown(t) ? 1u : 0u;
    const std::size_t all = new_.templates.size();
    std::string count = shown == all ? std::to_string(all) + (all == 1 ? " template" : " templates") : std::to_string(shown) + " of " + std::to_string(all) + " templates";
    if (shown > 6) count += " \xC2\xB7 scroll for more";
    if (all > 0 && shown == 0) count = "No template matches";
    if (ui::Element* e = doc.find("new-count")) e->set_text(all == 0 ? std::string() : count);
}

}  // namespace jage::hub
