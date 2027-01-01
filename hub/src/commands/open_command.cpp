#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app/hub_app.hpp"
#include "app/instance.hpp"
#include "first_install.hpp"
#include "identity.hpp"
#include "commands/run.hpp"
#include "pages/pages.hpp"
#include "projects.hpp"
#include "self_update.hpp"
#include "jage/core/command.hpp"
#include "jage/build/hub_package.hpp"
#include "jage/core/diagnostics.hpp"
#include "jage/core/json.hpp"
#include "jage/platform/file.hpp"
#include "jage/platform/process.hpp"
#include "jage/platform/time.hpp"
#include "jage/platform/window.hpp"
#include "state.hpp"

namespace jage::hub {

namespace {

constexpr std::string_view kUsage =
    "[--page <page>] [--project <folder>] [--engine <commit>] [--json] [--headless] [--frames <n>] [--screenshot <png>] [--size <w>x<h>] [--scale <n>] [--after-update <token>] "
    "[--add-feed] [--uninstall] [--installed-at <wall ns>]";
constexpr int kMaxSide = 8192;

struct OpenOptions {
    std::string page, project, engine, screenshot, after_update, installed_at;
    bool json = false, headless = false, add_feed = false, uninstall = false;
    int frames = -1;
    float scale = 0;
    std::uint32_t width = 1280, height = 800;
};

int usage(std::string_view why) {
    std::printf("%.*s\nusage: jage-hub open %.*s\n", static_cast<int>(why.size()), why.data(), static_cast<int>(kUsage.size()), kUsage.data());
    return 2;
}

bool parse_count(std::string_view text, int& out) {
    if (text.empty() || text.size() > 9) return false;
    int v = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') return false;
        v = v * 10 + (c - '0');
    }
    out = v;
    return true;
}

// a wall time in ns, 0 when the text is none
std::int64_t parse_ns(std::string_view text) {
    if (text.empty() || text.size() > 19) return 0;
    std::int64_t v = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') return 0;
        v = v * 10 + (c - '0');
    }
    return v;
}

bool parse_size(std::string_view text, std::uint32_t& w, std::uint32_t& h) {
    const std::size_t x = text.find('x');
    int a = 0, b = 0;
    if (x == std::string_view::npos || !parse_count(text.substr(0, x), a) || !parse_count(text.substr(x + 1), b)) return false;
    if (a < 64 || b < 64 || a > kMaxSide || b > kMaxSide) return false;
    w = static_cast<std::uint32_t>(a);
    h = static_cast<std::uint32_t>(b);
    return true;
}

void print_result(bool json, std::string_view way, std::string_view page, std::uint32_t pid, std::string_view text) {
    if (!json) { std::printf("%.*s\n", static_cast<int>(text.size()), text.data()); return; }
    core::json::Object o;
    o.emplace_back("window", core::json::Value(way));
    o.emplace_back("page", page.empty() ? core::json::Value() : core::json::Value(page));
    if (pid != 0) o.emplace_back("pid", core::json::Value(static_cast<std::int64_t>(pid)));
    std::printf("%s", core::json::write(core::json::Value(std::move(o))).c_str());
}

#if defined(_WIN32)
std::string window_program() {
    const std::string dir = platform::executable_directory();
    for (const char* rel : {"../JAGE Hub.exe", "JAGE Hub.exe"}) {
        const std::string p = platform::normalize(platform::join(dir, rel));
        if (platform::exists(p)) return p;
    }
    return {};
}

// The console twin hands a person's window to JAGE Hub.exe, which takes the lock itself.
int start_window_program(platform::FileLock& lock, const OpenOptions& o) {
    lock.release();
    const std::string program = window_program();
    if (program.empty()) { std::printf("no JAGE Hub.exe beside %s\n", platform::executable_path().c_str()); return 1; }
    std::vector<std::string_view> args{"open"};
    if (!o.page.empty()) { args.emplace_back("--page"); args.emplace_back(o.page); }
    if (!o.project.empty()) { args.emplace_back("--project"); args.emplace_back(o.project); }
    if (!o.engine.empty()) { args.emplace_back("--engine"); args.emplace_back(o.engine); }
    if (!o.after_update.empty()) { args.emplace_back("--after-update"); args.emplace_back(o.after_update); }
    if (o.add_feed) args.emplace_back("--add-feed");
    if (o.uninstall) args.emplace_back("--uninstall");
    if (!o.installed_at.empty()) { args.emplace_back("--installed-at"); args.emplace_back(o.installed_at); }
    const std::uint32_t pid = platform::launch_detached(platform::ProgramClass::Engine, program, args);
    if (pid == 0) { std::printf("cannot start %s\n", program.c_str()); return 1; }
    print_result(o.json, "started", o.page, pid, "JAGE Hub started: " + program);
    return 0;
}
#endif

#if defined(__linux__)
std::string no_display_sentence() {
    std::string wayland;
    const bool bare_wayland = platform::get_env("WAYLAND_DISPLAY", wayland) && !wayland.empty();
    return "JAGE Hub finds no display to open its window on. " +
           std::string(bare_wayland ? "This Wayland session offers no X display: install Xwayland" : "Start it in your desktop session") +
           ", or use its commands here: " + platform::executable_path() + " --help lists them.";
}
#endif

int open_window(const OpenOptions& o) {
    const std::string state = state_directory();
    const bool person = !o.headless && o.frames < 0 && o.screenshot.empty();
    if (std::string changed; !build::check_running_start(changed)) {
        report_start_error(changed + ". Install JAGE Hub again: " + std::string(hub_download_page()), person);
        return 1;
    }
    if (!person) {
        // a scripted run of a Hub outside the home draws the install page it would show a person, and never hands over
        const InstallSource own = start_way(start_facts(engine_home())) == StartWay::Install ? own_install_source() : InstallSource{};
        return run_window(state, WindowRun{o.page, o.frames < 0 ? 2 : o.frames, o.screenshot, o.width, o.height, o.scale, o.headless, false, nullptr, o.project, o.engine, o.after_update, {}, nullptr,
                                           own.kind == InstallKind::None ? StartWay::Run : StartWay::Install, own, o.add_feed, o.uninstall, parse_ns(o.installed_at)},
                          o.json);
    }
    std::string error;
    if (!make_state_directory(state, error)) { std::printf("%s\n", error.c_str()); return 1; }
    platform::FileLock lock;
    bool busy = false;
    if (!lock.acquire(instance_lock_path(state), &busy)) {
        if (!busy) { std::printf("cannot open %s\n", instance_lock_path(state).c_str()); return 1; }
        switch (forward_request(state, OpenRequest{o.page, 0, o.project, o.engine, o.uninstall, o.add_feed}, lock, kForwardWaitNs, error)) {
            case Forwarded::Taken:
            case Forwarded::Waiting:
                print_result(o.json, "forwarded", o.page, 0, o.page.empty() ? "JAGE Hub runs: its window comes forward" : "JAGE Hub runs: its window comes forward on " + o.page);
                return 0;
            case Forwarded::Failed:
                std::printf("%s\n", error.c_str());
                return 1;
            case Forwarded::TakeOver:
                core::emit(core::Severity::Info, "hub", "open: the running window ended before it read the request, so this start opens the window");
                break;
        }
    }
#if defined(_WIN32)
    if (face() == Face::Console) return start_window_program(lock, o);
#elif defined(__linux__)
    if (!platform::init()) { std::printf("%s\n", no_display_sentence().c_str()); return 1; }
#endif
    // a Hub outside the home hands a person's start to the home's Hub, or offers to install itself
    const std::string home = engine_home();
    StartWay way = start_way(start_facts(home));
    if (way == StartWay::HandOver) {
        std::vector<std::string> forward;
        for (const auto& [flag, value] : {std::pair<const char*, const std::string*>{"--page", &o.page}, {"--project", &o.project}, {"--engine", &o.engine}})
            if (!value->empty()) { forward.emplace_back(flag); forward.push_back(*value); }
        if (o.uninstall) forward.emplace_back("--uninstall");
        lock.release();
        if (hand_over(home, forward, system_launch(), error)) {
            core::emit(core::Severity::Info, "hub", "open: this copy hands over to the JAGE Hub of " + home);
            print_result(o.json, "handed-over", o.page, 0, "JAGE Hub of " + home + " started");
            return 0;
        }
        core::emit(core::Severity::Warning, "hub", "open: the hand-over failed, this copy opens its own window: " + error);
        way = StartWay::Install;
        if (!lock.acquire(instance_lock_path(state), &busy)) { std::printf("cannot open %s\n", instance_lock_path(state).c_str()); return 1; }
    }
    const InstallSource install = way == StartWay::Install ? own_install_source() : InstallSource{};
    (void)lock.write_note("JAGE Hub window, process " + std::to_string(platform::current_process_id()));
    install_diagnostics(state, face() == Face::Console, true);
    if (install.kind != InstallKind::None) {
        core::emit(core::Severity::Info, "hub", "open: this JAGE Hub lies outside " + home + "/hub and shows the install page");
        WindowRun r{o.page, -1, {}, o.width, o.height, 0, false, true, &lock, {}, {}, {}, {}, nullptr};
        r.way = StartWay::Install;
        r.install = install;
        return run_window(state, r, o.json);
    }
    const UpdateSetup setup = update_setup(state, home);
    std::string notice;
    // the waiting version is applied before a window opens, unless it no longer speaks to an installed engine (that click stays the person's),
    // and after Restart to update once the window is gone
    bool apply = o.after_update.empty() && !setup.build_folder && !batch_run() && [&] { ReadyHub r; return ready_update(setup, r) && r.engines_outside.empty(); }();
    while (true) {
        if (apply) {
            lock.release();
            ApplyResult a;
            std::string why;
            if (apply_update(setup, NewHubFace::Window, false, a, why) && a.confirmed) return 0;
            notice = a.why.empty() ? "JAGE Hub is not updated: " + why
                                   : "JAGE Hub " + a.version + " did not start (" + a.why + "): this version stays, and " + a.version +
                                         (a.pid == 0 ? " stays ready for the next try." : " is not offered again.");
            core::emit(core::Severity::Warning, "hub", "update: " + notice);
            // the new Hub was ended by the watch; its lock is free once the system has closed its files
            bool locked = false;
            for (int i = 0; i < 100 && !(locked = lock.acquire(instance_lock_path(state), &busy)); ++i) platform::sleep_ns(50'000'000);
            if (!locked) {
                report_start_error(notice + " Another JAGE Hub window holds " + instance_lock_path(state) + ".", true);
                return 1;
            }
            (void)lock.write_note("JAGE Hub window, process " + std::to_string(platform::current_process_id()));
        }
        bool restart = false;
        WindowRun r{o.page, -1, {}, o.width, o.height, 0, false, true, &lock, o.project, o.engine, o.after_update, notice, &restart};
        r.add_feed = o.add_feed;
        r.uninstall = o.uninstall;
        r.installed_at_ns = parse_ns(o.installed_at);
        if (o.after_update.empty() && !setup.build_folder) r.open_switch = open_switch_token(home, setup.running.version);
        const int code = run_window(state, r, o.json);
        if (!restart) return code;
        apply = true;
    }
}

int cmd_open(std::span<const std::string_view> args) {
    OpenOptions o;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string_view a = args[i];
        const bool has_value = i + 1 < args.size();
        if (a == "--json") o.json = true;
        else if (a == "--headless") o.headless = true;
        else if (a == "--page") { if (!has_value) return usage("--page needs a page"); o.page = std::string(args[++i]); }
        else if (a == "--project") {
            if (!has_value) return usage("--project needs a folder");
            const std::string_view folder = args[++i];
            o.project = platform::is_absolute(folder) ? platform::normalize(folder) : platform::normalize(platform::join(platform::current_directory(), folder));
        }
        else if (a == "--engine") { if (!has_value || args[i + 1].empty() || args[i + 1].starts_with("-")) return usage("--engine needs a commit"); o.engine = std::string(args[++i]); }
        else if (a == "--frames") { if (!has_value || !parse_count(args[i + 1], o.frames) || o.frames < 1) return usage("--frames needs a count of 1 or more"); ++i; }
        else if (a == "--screenshot") { if (!has_value) return usage("--screenshot needs a file"); o.screenshot = std::string(args[++i]); }
        else if (a == "--after-update") {
            if (!has_value || args[i + 1].empty() || args[i + 1].starts_with("-")) return usage("--after-update needs the token of the update");
            o.after_update = std::string(args[++i]);
        }
        else if (a == "--add-feed") o.add_feed = true;
        else if (a == "--uninstall") o.uninstall = true;
        else if (a == "--installed-at") {
            if (!has_value || parse_ns(args[i + 1]) <= 0) return usage("--installed-at needs the wall time in ns");
            o.installed_at = std::string(args[++i]);
        }
        else if (a == "--size") { if (!has_value || !parse_size(args[i + 1], o.width, o.height)) return usage("--size needs <w>x<h>, each 64 to 8192"); ++i; }
        else if (a == "--scale") {
            int s = 0;
            if (!has_value || !parse_count(args[i + 1], s) || s < 1 || s > 4) return usage("--scale needs 1 to 4");
            o.scale = static_cast<float>(s);
            ++i;
        } else {
            // an option of another Hub or engine version is ignored, so an older Hub serves a newer engine
            std::string ignored(a);
            if (a.starts_with("--") && has_value && !args[i + 1].starts_with("--")) ignored += " " + std::string(args[++i]);
            core::emit(core::Severity::Info, "hub", "open: ignored " + ignored + ", which this JAGE Hub does not know");
        }
    }
    if (!o.page.empty() && find_page(o.page) == nullptr) {
        core::emit(core::Severity::Info, "hub", "open: this JAGE Hub has no page " + o.page + ", it opens on its own page");
        o.page.clear();
    }
    if (o.page.empty() && !o.project.empty()) o.page = "projects";
    if (batch_run()) o.headless = true;
    return open_window(o);
}

}  // namespace

}  // namespace jage::hub

JAGE_COMMAND("open", "hub", "bring the JAGE Hub window up on a page, or render a page into a file", jage::hub::kUsage, &jage::hub::cmd_open, Runs);
