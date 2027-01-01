#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "manual.hpp"
#include "new_project.hpp"
#include "jage/core/command.hpp"
#include "jage/core/json.hpp"
#include "state.hpp"

namespace jage::hub {

namespace {

namespace j = core::json;

constexpr std::string_view kUsage = "list [--engine <commit>] [--json]";

int usage(std::string_view why) {
    std::printf("%.*s\nusage: jage-hub template %.*s\n", static_cast<int>(why.size()), why.data(), static_cast<int>(kUsage.size()), kUsage.data());
    return 2;
}

int refuse(std::string_view sentence) {
    const std::string shown = clean_line(sentence, 4000);
    std::printf("%s\n", shown.c_str());
    return 1;
}

int cmd_list(std::span<const std::string_view> args) {
    std::string engine_word;
    bool json = false;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string_view a = args[i];
        if (a == "--json") json = true;
        else if (a == "--engine") { if (i + 1 >= args.size()) return usage("--engine needs a commit"); engine_word = std::string(args[++i]); }
        else return usage("unexpected " + std::string(a));
    }
    const std::string home = engine_home();
    const std::vector<InstalledEngineRef> engines = installed_engines(home);
    std::string refusal;
    const InstalledEngineRef* engine = new_project_engine(engines, engine_word, refusal);
    if (engine == nullptr) return refuse(refusal);
    const EngineClient client = engine_client(state_directory(), home, *engine);
    const std::string label = "engine " + engine_text(*engine);
    if (const Gate g = client.gate("templates"); !g.offered) return refuse(label + " " + g.sentence);
    const Answer a = client.query("templates", Params{});
    if (!a.ok()) return refuse(a.sentence);
    if (json) {
        std::printf("%s", j::write(a.value).c_str());
        return 0;
    }
    std::printf("%s\n", label.c_str());
    for (const TemplateCard& t : read_templates(a.value)) {
        std::string line = t.id + "  " + t.title + (t.description.empty() ? std::string() : ": " + t.description);
        for (std::size_t i = 0; i < t.platforms.size(); ++i) line += (i == 0 ? " (made for " : ", ") + t.platforms[i] + (i + 1 == t.platforms.size() ? ")" : "");
        std::printf("%s\n", line.c_str());
    }
    return 0;
}

int cmd_template(std::span<const std::string_view> args) {
    if (args.empty()) return usage("template needs list");
    if (args[0] == "list") return cmd_list(args.subspan(1));
    return usage("unknown template command " + std::string(args[0]));
}

}  // namespace

}  // namespace jage::hub

JAGE_COMMAND("template", "hub", "the templates of an installed engine, the gallery of New project", jage::hub::kUsage, &jage::hub::cmd_template, None);
