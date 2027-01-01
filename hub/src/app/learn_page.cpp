// The Learn page: the chosen engine's guides, topics over its guides and chapters, its manual as the reference.
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "app/elements.hpp"
#include "app/hub_app.hpp"
#include "app/look.hpp"
#include "jage/core/diagnostics.hpp"
#include "state.hpp"

namespace jage::hub {

void HubApp::set_learn_engine(std::string_view commit) {
    const std::vector<InstalledEngineRef> engines = installed_engines(options_.home);
    const InstalledEngineRef* e = find_engine(engines, commit);
    if (e == nullptr) {
        core::emit(core::Severity::Info, "hub", "open: no engine of commit " + std::string(commit) + " is installed, Learn keeps its engine");
        return;
    }
    learn_engine_ = e->commit;
    if (!manual_.ok) manual_ = Manual{};
    open_index_when_read_ = false;
    learn_dirty_ = true;
}

void HubApp::refresh_learn() {
    ui::Document& doc = document();
    engines_ = installed_engines(options_.home);
    std::string refusal;
    const InstalledEngineRef* engine = chosen_engine(engines_, learn_engine_, refusal);
    if (engine == nullptr && !learn_engine_.empty()) engine = chosen_engine(engines_, {}, refusal);
    ui::Element* choice = doc.find("learn-engine");
    std::string choices;
    std::size_t selected = 0;
    for (std::size_t i = 0; i < engines_.size(); ++i) {
        if (!choices.empty()) choices += ",";
        choices += choice_word(engine_choice_text(engines_[i].version, engines_[i].commit, engines_[i].modules));
        if (engine != nullptr && engines_[i].commit == engine->commit) selected = i;
    }
    if (choice != nullptr) {
        choice->set_attribute("choices", choices);
        choice->set_selected_index(selected);
        choice->set_enabled(!engines_.empty());
        mark_current_choice(*choice, engine != nullptr && engine->current);
    }
    if (engine == nullptr) {
        manual_ = Manual{};
        open_index_when_read_ = false;
        set_line("learn-line", "No engine is installed: the Engines page installs one.", false);
        build_learn();
        return;
    }
    learn_engine_ = engine->commit;
    if (manual_.commit == engine->commit) {
        set_line("learn-line", "", false);
        build_learn();
        // Help > Manual asks for this read's index once: a read that failed ends the wish too
        if (open_index_when_read_) {
            open_index_when_read_ = false;
            if (manual_.ok) open_manual(0);
        }
        return;
    }
    if (learn_loading_ == engine->commit) return;
    learn_loading_ = engine->commit;
    set_line("learn-line", "Reading the manual of engine " + engine_name(engine->version, engine->commit, engine->modules) + " ...", false);
    auto result = std::make_shared<Manual>();
    background_.run([result, state = options_.state, home = options_.home, e = *engine] { *result = read_manual(state, home, e); },
                    [this, result] {
                        if (result->commit != learn_loading_) return;
                        learn_loading_.clear();
                        manual_ = std::move(*result);
                        learn_dirty_ = true;
                    });
}

void HubApp::build_learn() {
    ui::Document& doc = document();
    ui::Element* view = doc.find("learn-chapters");
    if (view == nullptr) return;
    ui::Element* list = &scroll_content(*view);
    list->clear_children();
    if (!manual_.commit.empty() && !manual_.ok) set_line("learn-line", manual_.refusal, false);
    if (manual_.ok) {
        if (manual_.chapters.empty() && manual_.index.empty() && manual_.guides.empty()) set_line("learn-line", "The manual of this engine lists no page.", false);
        build_learn_guides(*list);
        if (learn_search_.empty()) build_learn_topics(*list);
        build_learn_reference(*list);
        (void)doc.update();
        for (const char* grid : {"learn-guides", "learn-topics"})
            if (ui::Element* e = doc.find(grid)) (void)fit_grid(*e, grid == std::string_view("learn-guides") ? kGuideMinWidth : kTopicMinWidth, kGridGap);
    }
    main_window().dirty = true;
}

namespace {

// "intermediate" as a person reads it: "Intermediate"
std::string word_title(std::string_view word) {
    std::string out(word);
    for (char& c : out)
        if (c == '-' || c == '_') c = ' ';
    if (!out.empty()) out.front() = static_cast<char>(std::toupper(static_cast<unsigned char>(out.front())));
    return out;
}

// The Learn page's topics: the engine's guides by id and its chapters by the words their titles start with.
struct Topic {
    std::string id, title, icon;
    std::vector<std::string> guides, chapters;
};

const std::vector<Topic>& topics() {
    static const std::vector<Topic> all{
        {"editor-scenes", "Editor & Scenes", "folder", {"01-quickstart"}, {"Editor shell", "Scene document", "Your first game", "CSG", "Headless batch"}},
        {"3d-blender", "3D & Blender", "cube-small", {"02-blender-models"}, {"Assets", "Animation", "Terrain", "Splines", "Water", "Streaming"}},
        {"csharp", "C# Scripting", "code-small", {"03-csharp-scripting"}, {"Language surfaces", "ECS", "Schema", "Tweens", "Time domain", "Python"}},
        {"ui-hud", "UI & HUD", "layout-small", {"04-ui-and-hud"}, {"UI runtime", "Text", "Sprites"}},
        {"lighting-shaders", "Lighting & Shaders", "sun", {"05-lighting-materials"}, {"Renderer", "Shader", "Render graph", "Weather and sky", "VFX", "RHI"}},
        {"physics-audio", "Physics & Audio", "physics", {"06-physics-audio-build"}, {"Physics", "Audio", "Coordinates"}},
        {"multiplayer", "Multiplayer", "network", {}, {"Transport", "Replication", "Hosting", "Persistence", "Debug channel"}},
        {"build-export", "Build & Export", "ship", {"06-physics-audio-build"}, {"Building and the CLI", "Build, pack", "Player", "Project packages", "Splash screen", "AR"}},
    };
    return all;
}

bool starts_with_word(std::string_view title, std::string_view word) {
    if (title.size() < word.size()) return false;
    for (std::size_t i = 0; i < word.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(title[i])) != std::tolower(static_cast<unsigned char>(word[i]))) return false;
    return title.size() == word.size() || std::isalpha(static_cast<unsigned char>(title[word.size()])) == 0;
}

bool in_topic(const Topic& t, const ManualChapter& c) {
    return std::any_of(t.chapters.begin(), t.chapters.end(), [&c](const std::string& w) { return starts_with_word(c.title, w); });
}

bool in_topic(const Topic& t, const ManualGuide& g) { return std::find(t.guides.begin(), t.guides.end(), g.id) != t.guides.end(); }

constexpr const char* kGuideIcons[] = {"cube", "box", "code", "layout", "sun", "physics", "network", "ship"};

std::string plural(std::size_t n, const char* one, const char* many) { return std::to_string(n) + " " + (n == 1 ? one : many); }

}  // namespace

void HubApp::build_learn_guides(ui::Element& list) {
    const std::vector<ManualGuide>& guides = manual_.guides;
    if (guides.empty()) {
        // an engine before contract 1.18 names no guides: its manual's chapters stand in below
        ui::Element& note = add_child(list, "VisualElement", "learn-no-guides", "hub-card hub-panel", {});
        add_child(note, "Label", {}, "hub-card-title", "Guides come with newer engines");
        add_child(note, "Label", "learn-no-guides-text", "hub-detail", "Engine " + manual_.version + " names no guides: its manual's chapters are below.");
        return;
    }
    std::vector<std::size_t> shown;
    for (std::size_t i = 0; i < guides.size(); ++i)
        if (search_finds(learn_search_, {guides[i].title, guides[i].summary, guides[i].category})) shown.push_back(i);
    ui::Element& head = add_child(list, "VisualElement", {}, "hub-section-head", {});
    add_child(head, "Label", "learn-guides-title", "hub-section-title hub-grow", "Start here \xC2\xB7 Step-by-step guides");
    add_child(head, "Label", "learn-guides-count", "hub-section-note",
              shown.empty() ? std::string("No guide matches") : plural(shown.size(), "guide", "guides") + " \xC2\xB7 open offline in your browser");
    if (shown.empty()) return;
    ui::Element& grid = add_child(list, "VisualElement", "learn-guides", "hub-tiles", {});
    for (const std::size_t i : shown) {
        const ManualGuide& g = guides[i];
        const std::string tone = "tone-" + std::to_string(i % 8);
        ui::Element& card = add_child(grid, "Button", "learn-guide-" + g.id, "hub-card hub-tut", {});
        card.on_click = [this, id = g.id](ui::Element&) { open_guide(id); };
        ui::Element& top = add_child(card, "VisualElement", {}, "hub-row", {});
        ui::Element& tile = add_child(top, "VisualElement", "learn-guide-icon-" + g.id, "hub-tut-tile " + tone, {});
        add_icon(tile, {}, kGuideIcons[i % 8]);
        add_child(top, "VisualElement", {}, "hub-grow", {});
        std::string meta = word_title(g.level);
        if (g.minutes > 0) meta += (meta.empty() ? "" : " \xC2\xB7 ") + std::to_string(g.minutes) + " min";
        if (!meta.empty()) add_child(top, "Label", "learn-guide-meta-" + g.id, "hub-chip", meta);
        add_child(card, "Label", "learn-guide-title-" + g.id, "hub-tut-title", g.title);
        add_child(card, "Label", "learn-guide-summary-" + g.id, "hub-tut-text", g.summary);
        add_child(card, "VisualElement", {}, "hub-grow", {});
        add_child(card, "Label", {}, "hub-tone-link " + tone, "Start guide \xE2\x86\x92");
    }
}

void HubApp::build_learn_topics(ui::Element& list) {
    struct Shown {
        const Topic* topic;
        std::size_t index, guides;
        std::vector<const ManualChapter*> chapters;
    };
    std::vector<Shown> shown;
    for (std::size_t k = 0; k < topics().size(); ++k) {
        const Topic& t = topics()[k];
        Shown s{&t, k, static_cast<std::size_t>(std::count_if(manual_.guides.begin(), manual_.guides.end(), [&t](const ManualGuide& g) { return in_topic(t, g); })), {}};
        for (const ManualChapter& c : manual_.chapters)
            if (in_topic(t, c)) s.chapters.push_back(&c);
        if (s.guides > 0 || !s.chapters.empty()) shown.push_back(std::move(s));
    }
    if (std::none_of(shown.begin(), shown.end(), [this](const Shown& s) { return s.topic->id == learn_topic_; })) learn_topic_.clear();
    if (shown.empty()) return;
    ui::Element& head = add_child(list, "VisualElement", {}, "hub-section-head", {});
    add_child(head, "Label", {}, "hub-section-title hub-grow", "Explore by topic");
    ui::Element& tiles = add_child(list, "VisualElement", "learn-topics", "hub-tiles", {});
    const Shown* open = nullptr;
    for (const Shown& s : shown) {
        const Topic& t = *s.topic;
        if (t.id == learn_topic_) open = &s;
        ui::Element& tile = add_child(tiles, "Button", "learn-topic-" + t.id, t.id == learn_topic_ ? "hub-topic selected" : "hub-topic", {});
        ui::Element& icon = add_child(tile, "VisualElement", {}, "hub-tut-tile tone-" + std::to_string(s.index % 8), {});
        add_icon(icon, {}, t.icon);
        ui::Element& copy = add_child(tile, "VisualElement", {}, "hub-topic-copy", {});
        add_child(copy, "Label", "learn-topic-title-" + t.id, "hub-card-title", t.title);
        std::string meta = s.guides > 0 ? plural(s.guides, "guide", "guides") : std::string();
        if (!s.chapters.empty()) meta += (meta.empty() ? "" : " \xC2\xB7 ") + plural(s.chapters.size(), "chapter", "chapters");
        add_child(copy, "Label", "learn-topic-meta-" + t.id, "hub-card-meta", meta);
        tile.on_click = [this, id = t.id](ui::Element&) {
            learn_topic_ = learn_topic_ == id ? std::string() : id;
            learn_dirty_ = true;
        };
    }
    if (open == nullptr || open->chapters.empty()) return;
    ui::Element& card = add_child(list, "VisualElement", "learn-topic-chapters", "hub-card hub-chapters", {});
    add_child(card, "Label", {}, "hub-card-title", open->topic->title + " \xC2\xB7 " + plural(open->chapters.size(), "chapter", "chapters") + " of the manual");
    for (const ManualChapter* c : open->chapters) {
        char number[24];
        std::snprintf(number, sizeof number, "%02lld", static_cast<long long>(c->number));
        add_child(card, "Button", "learn-topic-chapter-" + std::to_string(c->number), "hub-link", std::string(number) + "  " + c->title).on_click = [this, n = c->number](ui::Element&) {
            open_manual(n);
        };
    }
}

void HubApp::build_learn_reference(ui::Element& list) {
    const std::string& q = learn_search_;
    ui::Element& ref = add_child(list, "VisualElement", "learn-reference", "hub-card hub-reference", {});
    ui::Element& row = add_child(ref, "VisualElement", {}, "hub-row", {});
    ui::Element& tile = add_child(row, "VisualElement", {}, "hub-tut-tile", {});
    add_icon(tile, {}, "book");
    ui::Element& text = add_child(row, "VisualElement", {}, "hub-topic-copy", {});
    add_child(text, "Label", "learn-reference-title", "hub-card-title", "Engine Internals & C++ Reference");
    add_child(text, "Label", {}, "hub-card-meta wrap", "The manual's " + std::to_string(manual_.chapters.size()) + " chapters for engine developers: ECS, RHI, render graph, shaders, the CLI.");
    if (!manual_.index.empty()) add_child(row, "Button", "learn-index", "hub-button", "Open Docs Portal \xE2\x86\x97").on_click = [this](ui::Element&) { open_manual(0); };
    // a search lists the chapters it finds; otherwise the disclosure opens them, open from the start when the engine names no guides
    const bool searching = !q.empty();
    const bool open = searching || learn_reference_open_.value_or(manual_.guides.empty());
    if (!searching && !manual_.chapters.empty()) {
        ui::Element& line = add_child(ref, "VisualElement", {}, "hub-disclosure-row", {});
        add_disclosure(line, "learn-reference-toggle", open, open ? "Hide the chapters" : "Show all " + std::to_string(manual_.chapters.size()) + " chapters").on_click =
            [this, open](ui::Element&) {
                learn_reference_open_ = !open;
                learn_dirty_ = true;
            };
    }
    if (!open) return;
    std::size_t found = 0;
    for (const ManualChapter& c : manual_.chapters) {
        if (!search_finds(q, {c.title})) continue;
        ++found;
        char number[24];
        std::snprintf(number, sizeof number, "%02lld", static_cast<long long>(c.number));
        add_child(ref, "Button", "learn-chapter-" + std::to_string(c.number), "hub-link", std::string(number) + "  " + c.title).on_click = [this, n = c.number](ui::Element&) { open_manual(n); };
    }
    if (searching && found == 0) add_child(ref, "Label", "learn-no-chapter", "hub-detail", "No chapter matches " + q + ".");
}

void HubApp::open_manual(std::int64_t number) {
    std::string refusal;
    const std::string page = checked_manual_page(manual_, number, refusal);
    if (page.empty()) {
        set_line("learn-line", refusal, true);
        return;
    }
    opened_page_ = page;
    if (!options_.person || options_.headless || batch_run()) return;
    if (!open_manual_page(page)) set_line("learn-line", "The system's program for HTML files did not open " + page, true);
}

void HubApp::open_guide(const std::string& id) {
    std::string refusal;
    const std::string page = checked_guide_page(manual_, id, refusal);
    if (page.empty()) {
        set_line("learn-line", refusal, true);
        return;
    }
    opened_page_ = page;
    if (!options_.person || options_.headless || batch_run()) return;
    if (!open_manual_page(page)) set_line("learn-line", "The system's program for HTML files did not open " + page, true);
}

}  // namespace jage::hub
