#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "manual.hpp"
#include "jage/core/command.hpp"
#include "jage/core/json.hpp"
#include "state.hpp"

namespace jage::hub {

namespace {

namespace j = core::json;

constexpr std::string_view kUsage = "list [--engine <commit>] [--json] | open [--chapter <n> | --guide <id>] [--engine <commit>] [--json]";

int usage(std::string_view why) {
    std::printf("%.*s\nusage: jage-hub manual %.*s\n", static_cast<int>(why.size()), why.data(), static_cast<int>(kUsage.size()), kUsage.data());
    return 2;
}

int refuse(std::string_view sentence) {
    const std::string shown = clean_line(sentence, 4000);
    std::printf("%s\n", shown.c_str());
    return 1;
}

bool parse_chapter(std::string_view text, std::int64_t& out) {
    if (text.empty() || text.size() > 3) return false;
    out = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') return false;
        out = out * 10 + (c - '0');
    }
    return out >= 1;
}

struct Words {
    std::string engine;
    std::int64_t chapter = 0;
    std::string guide;
    bool json = false;
};

int parse(std::span<const std::string_view> args, bool takes_chapter, Words& w) {
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string_view a = args[i];
        const bool has_value = i + 1 < args.size();
        if (a == "--json") w.json = true;
        else if (a == "--engine") { if (!has_value) return usage("--engine needs a commit"); w.engine = std::string(args[++i]); }
        else if (a == "--chapter" && takes_chapter) { if (!has_value || !parse_chapter(args[i + 1], w.chapter)) return usage("--chapter needs a chapter number of 1 or more"); ++i; }
        else if (a == "--guide" && takes_chapter) { if (!has_value || args[i + 1].empty()) return usage("--guide needs a guide's id"); w.guide = std::string(args[++i]); }
        else return usage("unexpected " + std::string(a));
    }
    if (!w.guide.empty() && w.chapter != 0) return usage("open takes --chapter or --guide, not both");
    return 0;
}

// The manual of the engine `w` names; false with the sentence printed.
bool manual_of(const Words& w, Manual& out, int& code) {
    const std::string home = engine_home();
    const std::vector<InstalledEngineRef> engines = installed_engines(home);
    std::string refusal;
    const InstalledEngineRef* engine = chosen_engine(engines, w.engine, refusal);
    if (engine == nullptr) { code = refuse(refusal); return false; }
    out = read_manual(state_directory(), home, *engine);
    if (!out.ok) { code = refuse(out.refusal); return false; }
    return true;
}

int cmd_list(std::span<const std::string_view> args) {
    Words w;
    if (const int code = parse(args, false, w); code != 0) return code;
    Manual m;
    int code = 0;
    if (!manual_of(w, m, code)) return code;
    if (w.json) {
        std::printf("%s", j::write(m.answer).c_str());
        return 0;
    }
    std::printf("engine %s (%s)\nindex %s\n", m.version.c_str(), m.commit.c_str(), clean_line(m.index, 2000).c_str());
    for (const ManualGuide& g : m.guides) std::printf("guide %s %s  %s\n", g.id.c_str(), g.title.c_str(), clean_line(g.file, 2000).c_str());
    for (const ManualChapter& c : m.chapters) std::printf("%02lld %s  %s\n", static_cast<long long>(c.number), c.title.c_str(), clean_line(c.file, 2000).c_str());
    return 0;
}

int cmd_open(std::span<const std::string_view> args) {
    Words w;
    if (const int code = parse(args, true, w); code != 0) return code;
    Manual m;
    int code = 0;
    if (!manual_of(w, m, code)) return code;
    std::string refusal;
    const std::string page = w.guide.empty() ? checked_manual_page(m, w.chapter, refusal) : checked_guide_page(m, w.guide, refusal);
    if (page.empty()) return refuse(refusal);
    const bool opened = open_manual_page(page);
    if (!opened && !batch_run()) return refuse("the system's program for HTML files did not open " + page);
    if (w.json) {
        j::Object o;
        o.emplace_back("page", j::Value(page));
        o.emplace_back("opened", j::Value(opened));
        std::printf("%s", j::write(j::Value(std::move(o))).c_str());
    } else {
        std::printf("%s %s\n", opened ? "opened" : "the page is", page.c_str());
    }
    return 0;
}

int cmd_manual(std::span<const std::string_view> args) {
    if (args.empty()) return usage("manual needs list or open");
    if (args[0] == "list") return cmd_list(args.subspan(1));
    if (args[0] == "open") return cmd_open(args.subspan(1));
    return usage("unknown manual command " + std::string(args[0]));
}

}  // namespace

}  // namespace jage::hub

JAGE_COMMAND("manual", "hub", "the manual of an installed engine: list its guides and chapters, open a page in the system's program for HTML", jage::hub::kUsage,
             &jage::hub::cmd_manual, None);
