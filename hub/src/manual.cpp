#include "manual.hpp"

#include <string>
#include <utility>

#include "jage/platform/file.hpp"
#include "jage/platform/process.hpp"
#include "state.hpp"

namespace jage::hub {

namespace {

namespace j = core::json;

std::string lower_ascii(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    return out;
}

std::string text_of(const j::Value& v, std::string_view key) {
    const j::Value* m = v.find(key);
    return m != nullptr && m->type() == j::Type::String ? m->as_string() : std::string();
}

}  // namespace

const InstalledEngineRef* chosen_engine(const std::vector<InstalledEngineRef>& engines, std::string_view commit, std::string& refusal) {
    refusal.clear();
    if (!commit.empty()) {
        return find_engine_word(engines, commit, refusal);
    }
    if (const InstalledEngineRef* e = current_engine(engines)) return e;
    if (!engines.empty()) return &engines.front();
    refusal = "no engine is installed: install one first";
    return nullptr;
}

Manual read_manual(std::string_view state, std::string_view home, const InstalledEngineRef& engine) {
    Manual out;
    out.commit = engine.commit;
    out.version = engine.version;
    out.folder = engine.folder;
    const EngineClient client = engine_client(state, home, engine);
    if (const Gate g = client.gate("manual"); !g.offered) {
        out.refusal = "engine " + engine_text(engine) + " " + g.sentence;
        return out;
    }
    Answer a = client.query("manual", Params{});
    if (!a.ok()) {
        out.refusal = a.sentence;
        return out;
    }
    out.index = text_of(a.value, "index");
    if (const j::Value* guides = a.value.find("guides"); guides != nullptr && guides->type() == j::Type::Array) {
        for (const j::Value& g : guides->as_array()) {
            const j::Value* minutes = g.find("minutes");
            ManualGuide guide{clean_line(text_of(g, "id"), 200), clean_line(text_of(g, "title"), 400), clean_line(text_of(g, "summary"), 1000), clean_line(text_of(g, "category"), 100),
                              clean_line(text_of(g, "level"), 100), text_of(g, "file"), minutes != nullptr && minutes->type() == j::Type::Int ? minutes->as_int() : 0};
            if (!guide.id.empty() && !guide.title.empty()) out.guides.push_back(std::move(guide));
        }
    }
    if (const j::Value* chapters = a.value.find("chapters"); chapters != nullptr && chapters->type() == j::Type::Array) {
        for (const j::Value& c : chapters->as_array()) {
            const j::Value* n = c.find("number");
            ManualChapter ch;
            ch.number = n != nullptr && n->type() == j::Type::Int ? n->as_int() : 0;
            ch.title = clean_line(text_of(c, "title"), 400);
            ch.file = text_of(c, "file");
            out.chapters.push_back(std::move(ch));
        }
    }
    out.answer = std::move(a.value);
    out.ok = true;
    return out;
}

std::string manual_page(const Manual& m, std::int64_t number) {
    if (number == 0) return m.index;
    for (const ManualChapter& c : m.chapters)
        if (c.number == number) return c.file;
    return {};
}

namespace {

std::string manual_label(const Manual& m) { return "the manual of engine " + engine_text(m.version, m.commit, module_names(m.folder, m.commit)); }

// a page the manual names when it is an HTML file inside the engine's folder; else empty with the sentence
std::string checked_page(const Manual& m, const std::string& page, std::string& refusal) {
    const std::string which = manual_label(m);
    const std::string shown = clean_line(page, 2000);
    const std::string ext = lower_ascii(platform::extension(page));
    if (!platform::is_absolute(page) || (ext != ".html" && ext != ".htm")) {
        refusal = which + " names " + shown + ", which is no HTML page by its absolute path";
        return {};
    }
    const std::string resolved = platform::resolved_path(page), root = platform::resolved_path(m.folder);
    if (resolved.empty() || platform::is_directory(resolved)) {
        refusal = "the manual page " + shown + " is not there";
        return {};
    }
    if (root.empty() || !resolved.starts_with(root + "/")) {
        refusal = which + " names " + shown + ", which lies outside that engine's folder " + clean_line(m.folder, 2000);
        return {};
    }
    return resolved;
}

}  // namespace

std::string checked_manual_page(const Manual& m, std::int64_t number, std::string& refusal) {
    const std::string page = manual_page(m, number);
    if (page.empty()) {
        refusal = manual_label(m) + (number == 0 ? " has no index" : " has no chapter " + std::to_string(number));
        return {};
    }
    return checked_page(m, page, refusal);
}

std::string checked_guide_page(const Manual& m, std::string_view id, std::string& refusal) {
    for (const ManualGuide& g : m.guides)
        if (g.id == id) return checked_page(m, g.file, refusal);
    refusal = manual_label(m) + " has no guide " + clean_line(id, 200);
    return {};
}

bool open_manual_page(std::string_view file) {
    if (file.empty() || batch_run()) return false;
    return platform::open_in_default_app(file);
}

}  // namespace jage::hub
