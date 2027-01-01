#include "commands/run.hpp"

#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "commands/hub_side.hpp"
#include "engine_client.hpp"
#include "first_install.hpp"
#include "projects.hpp"
#include "public_source.hpp"
#include "jage/core/command.hpp"
#include "jage/core/diagnostics.hpp"
#include "jage/platform/file.hpp"
#include "jage/platform/process.hpp"
#include "state.hpp"

namespace jage::hub {

namespace {
Face g_face = Face::Console;

// the engine libraries register their own tool commands; the Hub runs and lists the commands of its subsystem only
const core::Command* find_hub_command(std::string_view name) {
    for (const core::Command& c : core::commands())
        if (c.name == name && c.subsystem == "hub") return &c;
    return nullptr;
}

// The commands that read the feeds, which find the public source among them; the window adds it itself.
bool reads_feeds(std::span<const std::string> args) {
    const std::string_view name = args.size() > 1 ? std::string_view(args[1]) : std::string_view(), sub = args.size() > 2 ? std::string_view(args[2]) : std::string_view();
    if (name == "hub") return sub == "check" || sub == "update" || sub == "settings";
    return name == "engine" || name == "feed" || name == "project" || name == "package" || name == "module";
}

std::string hub_help_text() {
    std::string text = "usage: " + std::string(core::program_name()) + " <command> [args]\n\n";
    for (const core::Command& c : core::commands()) {
        if (c.subsystem != "hub") continue;
        text += "  ";
        text += c.name;
        if (c.name.size() < 14) text.append(14 - c.name.size(), ' ');
        text += ' ';
        text += c.summary;
        text += '\n';
    }
    return text;
}
}  // namespace

Face face() noexcept { return g_face; }

std::string console_program_for(std::string_view program, bool windows) {
    const std::string dir(platform::parent_path(platform::normalize(program)));
    if (windows) {
        // the window program of an install folder lies one folder above bin\jage-hub.exe
        for (const char* rel : {"jage-hub.exe", "bin/jage-hub.exe"})
            if (const std::string p = platform::join(dir, rel); platform::exists(p)) return p;
        return platform::join(dir, "jage-hub.exe");
    }
    const std::string beside = platform::join(dir, "jage-hub");
    // the macOS bundle's program is the console program and the window in one
    return platform::exists(beside) ? beside : platform::normalize(program);
}

std::string console_program() {
#if defined(_WIN32)
    return console_program_for(platform::executable_path(), true);
#else
    return console_program_for(platform::executable_path(), false);
#endif
}

int run_main(std::span<const std::string> args, Face program_face) {
    platform::quiet_system_error_boxes(platform::CrashReports::Keep);
    g_face = program_face;
    core::set_program_name("jage-hub");
    (void)platform::set_env("JAGE_LAUNCHER", platform::executable_path());
    install_diagnostics(state_directory(), program_face == Face::Console, false);
    return run_command_line(args, program_face);
}

int run_command_line(std::span<const std::string> args, Face program_face) {
    g_face = program_face;
    const std::string_view name = args.size() < 2 ? std::string_view("open") : std::string_view(args[1]);
    if (name == "--help" || name == "-h") {
        const std::string help = hub_help_text();
        std::fwrite(help.data(), 1, help.size(), stdout);
        std::fflush(stdout);
        return 0;
    }
    if (name == "--hub-side") {
        const std::string side = hub_side_json();
        std::fwrite(side.data(), 1, side.size(), stdout);
        std::fflush(stdout);
        return 0;
    }
    const core::Command* c = find_hub_command(name);
    if (c == nullptr) {
        core::emit(core::Severity::Error, "hub", "unknown command " + std::string(name));
        const std::string help = hub_help_text();
        std::fwrite(help.data(), 1, help.size(), stdout);
        std::fflush(stdout);
        return 2;
    }
    // a setup program holds no console program yet, so it runs its own install for a script
    const bool setup_install = c->name == "hub" && args.size() > 2 && args[2] == "install" && own_install_source().kind == InstallKind::Resource;
    if (program_face == Face::Window && c->name != "open" && !setup_install) {
        core::emit(core::Severity::Error, "hub", "the window program runs open only; " + std::string(name) + " is a command of the console program jage-hub");
        return 2;
    }
    if (std::string error; reads_feeds(args) && !keep_public_source(state_directory(), engine_home(), error))
        core::emit(core::Severity::Warning, "hub", "the public source is not among the feeds: " + clean_line(error, 2000));
    std::vector<std::string_view> rest;
    for (std::size_t i = 2; i < args.size(); ++i) rest.emplace_back(args[i]);
    const int code = core::run_command(*c, rest);
    std::fflush(stdout);
    return code;
}

}  // namespace jage::hub
