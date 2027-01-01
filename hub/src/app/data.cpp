#include "app/data.hpp"

#include <string>
#include <string_view>

#include "jage/platform/file.hpp"
#include "jage/shaders/compiler.hpp"
#include "jage/shaders/target.hpp"
#include "jage/ui/canvas_requests.hpp"
#include "jage/ui/text_layout.hpp"

namespace jage::hub {

namespace {
#if defined(_WIN32)
constexpr std::string_view kTargets[] = {"dxil"};
#elif defined(__APPLE__)
constexpr std::string_view kTargets[] = {"metal"};
#else
constexpr std::string_view kTargets[] = {"spirv", "glsl-es"};
#endif
constexpr std::string_view kFiles[] = {"hub.uss", "tokens.uss", "hub.uxml"};
}  // namespace

std::string find_data_directory() {
    const std::string exe = platform::executable_directory();
    for (const char* rel : {"../Resources/share/jage-hub", "../share/jage-hub", "share/jage-hub"}) {
        const std::string dir = platform::normalize(platform::join(exe, rel));
        if (platform::exists(platform::join(dir, "hub.uss"))) return dir;
    }
    return {};
}

bool prepare_data(std::string_view data, std::string_view state, std::string& error) {
    for (const std::string_view f : kFiles) {
        const std::string path = platform::join(data, f);
        if (!platform::exists(path)) { error = "JAGE Hub's data lacks " + path; return false; }
    }
    const std::string fonts = platform::join(data, "fonts");
    if (!platform::exists(platform::join(fonts, ui::kChromeLatinFont))) { error = "JAGE Hub's data lacks the font " + platform::join(fonts, ui::kChromeLatinFont); return false; }
    const std::string set = platform::join(data, "shaders");
    const std::string library = platform::join(set, "library");
    if (!platform::is_directory(set) || !platform::is_directory(library)) { error = "JAGE Hub's compiled canvas shaders are missing: " + library + " is no folder"; return false; }
    shaders::set_cache_directory(platform::join(state, "shader-cache"));
    shaders::set_engine_library_path(library);
    shaders::set_precompiled_directory(set);
    for (const std::string_view name : kTargets) {
        shaders::Target target = shaders::Target::Spirv;
        if (!shaders::parse_target(name, target)) { error = "no shader target " + std::string(name); return false; }
        for (const shaders::CompileRequest& req : ui::canvas_requests(target)) {
            const shaders::CompileResult r = shaders::compile(req);
            if (!r.ok || !r.from_cache) {
                error = "JAGE Hub's compiled canvas shaders in " + set + " lack " + req.entry + " for " + std::string(name) + ": install JAGE Hub again";
                return false;
            }
        }
    }
    return true;
}

}  // namespace jage::hub
