// hub.commands: the console program's command table, its exit codes and the open command's rules.
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "app/instance.hpp"
#include "commands/run.hpp"
#include "engines.hpp"
#include "packages.hpp"
#include "projects.hpp"
#include "jage/assets/http.hpp"
#include "jage/build/export_package.hpp"
#include "jage/build/feed.hpp"
#include "jage/build/zip.hpp"
#include "jage/core/command.hpp"
#include "hub_fixture.hpp"
#include "jage/core/json.hpp"
#include "jage/core/sha256.hpp"
#include "jage/core/version.hpp"
#include "jage/platform/file.hpp"
#include "jage/platform/net.hpp"
#include "jage/platform/process.hpp"
#include "jage/platform/time.hpp"
#include "jage/platform/tls.hpp"
#include "jage/test/network.hpp"
#include "jage/test/test.hpp"
#include "hub_fixture.hpp"
#include "packaging.hpp"
#include "standin.hpp"
#include "state.hpp"

namespace p = jage::platform;
namespace j = jage::core::json;

namespace {

// The commands of the Hub: a command that is added adds its row here.
const std::vector<std::string> kTable = {"device", "doctor", "engine", "feed", "hub", "manual", "module", "open", "package", "project", "template"};

int g_probe_runs = 0;
int cmd_probe(std::span<const std::string_view>) {
    ++g_probe_runs;
    return 0;
}

p::ProcessResult hub(std::vector<std::string_view> args, const std::string& state) {
    p::ProcessResult r;
    const std::pair<std::string, std::string> env[] = {{"JAGE_HUB_STATE", state}, {"JAGE_BATCH", ""}};
    if (!p::run_process(p::ProgramClass::Engine, HUB_PROGRAM, args, r, {}, env)) std::printf("    cannot start %s\n", HUB_PROGRAM);
    return r;
}

// The console program with its state folder and the export home its engines are installed in.
p::ProcessResult hub_home(std::vector<std::string_view> args, const std::string& state, const std::string& home, bool batch = false) {
    p::ProcessResult r;
    const std::pair<std::string, std::string> env[] = {{"JAGE_HUB_STATE", state}, {"JAGE_EXPORT_HOME", home}, {"JAGE_BATCH", batch ? "1" : ""}};
    if (!p::run_process(p::ProgramClass::Engine, HUB_PROGRAM, args, r, {}, env)) std::printf("    cannot start %s\n", HUB_PROGRAM);
    return r;
}

// Waits up to 30 s until the stand-in's last start is its editor (a detached start); a hang guard, not a measure.
bool editor_started(const hubtest::Standin& s) {
    for (int i = 0; i < 1500; ++i) {
        const std::vector<std::vector<std::string>> c = hubtest::calls(s);
        if (!c.empty() && !c.back().empty() && c.back().front() == "editor") return true;
        p::sleep_ns(20'000'000);
    }
    return false;
}

std::vector<std::string> help_commands(const std::string& help) {
    std::vector<std::string> out;
    std::size_t pos = help.find("\n\n");
    if (pos == std::string::npos) return out;
    pos += 2;
    while (pos < help.size()) {
        const std::size_t end = help.find('\n', pos);
        const std::string line = help.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
        if (line.size() > 2 && line[0] == ' ' && line[1] == ' ') out.push_back(line.substr(2, line.find(' ', 2) - 2));
        if (end == std::string::npos) break;
        pos = end + 1;
    }
    return out;
}

std::string read_log(const std::string& state) {
    std::string text;
    (void)p::read_text(jage::hub::log_path(state), text);
    return text;
}

}  // namespace

JAGE_COMMAND("hub-test-probe", "hub", "a Hub command of the test program only", "", &cmd_probe, None);

JAGE_TEST(commands, the_command_table_is_exactly_the_hubs_and_the_usage_names_jage_hub) {
    const jage::test::TempDir tmp("hub-commands-table");
    const p::ProcessResult help = hub({"--help"}, tmp.path());
    JAGE_CHECK(help.exit_code == 0 && help.stdout_text.starts_with("usage: jage-hub <command> [args]\n\n"));
    const std::vector<std::string> names = help_commands(help.stdout_text);
    if (names != kTable) std::printf("    the program's commands:%s\n", [&] { std::string s; for (const std::string& n : names) s += " " + n; return s; }().c_str());
    JAGE_CHECK(names == kTable);
    const p::ProcessResult usage = hub({"open", "--help"}, tmp.path());
    JAGE_CHECK(usage.exit_code == 0 && usage.stdout_text.starts_with("usage: jage-hub open [--page <page>]"));
    // an unknown command is a usage error that prints the help
    const p::ProcessResult unknown = hub({"frobnicate"}, tmp.path());
    JAGE_CHECK(unknown.exit_code == 2 && unknown.stdout_text.starts_with("usage: jage-hub <command> [args]") && unknown.stderr_text.find("unknown command frobnicate") != std::string::npos);
    JAGE_CHECK(read_log(tmp.path()).find("error hub: unknown command frobnicate") != std::string::npos);
    // a tool command an engine library registers is no command of the Hub
    JAGE_CHECK(hub({"shader-compile", "--help"}, tmp.path()).exit_code == 2);
}

JAGE_TEST(commands, the_window_program_runs_open_only_and_the_console_program_every_hub_command) {
    const std::vector<std::string> line = {"jage-hub", "hub-test-probe"};
    g_probe_runs = 0;
    JAGE_CHECK(jage::hub::run_command_line(line, jage::hub::Face::Window) == 2 && g_probe_runs == 0);
    JAGE_CHECK(jage::hub::run_command_line(line, jage::hub::Face::Console) == 0 && g_probe_runs == 1);
    // a command of another subsystem with a Hub command's name is not the Hub's
    JAGE_CHECK(jage::hub::run_command_line(std::vector<std::string>{"jage-hub", "shader-compile"}, jage::hub::Face::Console) == 2);
}

JAGE_TEST(commands, open_ignores_options_it_does_not_know_with_a_log_line_and_refuses_a_bad_value_of_its_own) {
    const jage::test::TempDir tmp("hub-commands-open");
    const std::string state = tmp.child("state");
    // the options open knows are checked on every system
    JAGE_CHECK(hub({"open", "--frames", "many"}, state).exit_code == 2);
    JAGE_CHECK(hub({"open", "--frames", "0"}, state).exit_code == 2);
    JAGE_CHECK(hub({"open", "--size", "12x12"}, state).exit_code == 2);
    JAGE_CHECK(hub({"open", "--size", "9000x700"}, state).exit_code == 2);
    JAGE_CHECK(hub({"open", "--page"}, state).exit_code == 2);
    // a window runs: the test holds its lock and reads the request folder as the window does
    p::FileLock window;
    std::string error;
    if (!jage::hub::make_state_directory(state, error) || !window.acquire(jage::hub::instance_lock_path(state))) { JAGE_CHECK(false); return; }
    std::mutex mutex;
    std::vector<jage::hub::OpenRequest> served;
    std::atomic<bool> stop{false};
    std::thread reader([&] {
        while (!stop.load()) {
            std::vector<jage::hub::OpenRequest> got = jage::hub::take_requests(state);
            if (!got.empty()) {
                const std::lock_guard<std::mutex> hold(mutex);
                for (jage::hub::OpenRequest& r : got) served.push_back(std::move(r));
            }
            p::sleep_ns(10'000'000);
        }
    });
    const std::string glimmer = tmp.child("Projekte/\xC3\x9C" "ber Spiel \xE6\x97\xA5\xE6\x9C\xAC/Glimmer");
    const p::ProcessResult r = hub({"open", "--json", "--project", glimmer, "--page", "engines", "--engine", "14231da30f2a", "--from-the-future"}, state);
    // a page this Hub does not know is left out of the request; the plain text names what happened
    const p::ProcessResult plain = hub({"open", "--page", "marketplace"}, state);
    stop.store(true);
    reader.join();
    JAGE_CHECK(r.exit_code == 0 && r.stderr_text.empty());
    j::Value v;
    j::ParseError perror;
    JAGE_CHECK(j::parse(r.stdout_text, v, perror) && v.find("window") != nullptr && v.find("window")->as_string() == "forwarded" && v.find("page")->as_string() == "engines");
    JAGE_CHECK(plain.exit_code == 0 && plain.stdout_text == "JAGE Hub runs: its window comes forward\n");
    JAGE_CHECK(served.size() == 2 && served[0].page == "engines" && served[0].project == p::normalize(glimmer) && served[0].engine == "14231da30f2a");
    JAGE_CHECK(served[1].page.empty() && served[1].project.empty() && served[1].engine.empty());
    const std::string log = read_log(state);
    JAGE_CHECK(log.find("info hub: open: ignored --from-the-future, which this JAGE Hub does not know") != std::string::npos);
    JAGE_CHECK(log.find("ignored --project") == std::string::npos && log.find("ignored --engine") == std::string::npos);
}

JAGE_TEST(commands, open_draws_a_page_into_a_file_and_logs_its_first_paint) {
    if (!jage::test::windows_allowed()) return;
    // with windows allowed a render opens a window for four frames, logs its first paint and ends by itself
    const jage::test::TempDir tmp("hub-commands-window");
    const p::ProcessResult r = hub({"open", "--frames", "4", "--page", "learn"}, tmp.path());
    JAGE_CHECK(r.exit_code == 0 && read_log(tmp.path()).find("info hub: start: hub-window ") != std::string::npos);
    const p::ProcessResult shot = hub({"open", "--screenshot", tmp.child("learn.png"), "--page", "learn"}, tmp.path());
    JAGE_CHECK(shot.exit_code == 0 && p::exists(tmp.child("learn.png")));
}

#if defined(__linux__)
JAGE_TEST(commands, linux_open_without_a_display_names_what_to_do_and_every_command_still_works) {
    const jage::test::TempDir tmp("hub-commands-nodisplay");
    const std::string state = tmp.child("state");
    std::string had_display, had_wayland;
    const bool display = p::get_env("DISPLAY", had_display), wayland = p::get_env("WAYLAND_DISPLAY", had_wayland);
    (void)p::unset_env("DISPLAY");
    (void)p::unset_env("WAYLAND_DISPLAY");
    // not a batch run: a person at a terminal without a desktop
    const p::ProcessResult bare = hub({"open"}, state);
    (void)p::set_env("WAYLAND_DISPLAY", "wayland-0");
    const p::ProcessResult without_x = hub({"open"}, state);
    (void)p::unset_env("WAYLAND_DISPLAY");
    const p::ProcessResult list = hub({"project", "list"}, state), shot = hub({"open", "--headless", "--page", "learn", "--screenshot", tmp.child("p.png")}, state);
    if (display) (void)p::set_env("DISPLAY", had_display);
    if (wayland) (void)p::set_env("WAYLAND_DISPLAY", had_wayland);
    const std::string head = "JAGE Hub finds no display to open its window on. ", tail = ", or use its commands here: " + std::string(HUB_PROGRAM) + " --help lists them.\n";
    JAGE_CHECK(bare.exit_code == 1 && bare.stdout_text == head + "Start it in your desktop session" + tail);
    JAGE_CHECK(without_x.exit_code == 1 && without_x.stdout_text == head + "This Wayland session offers no X display: install Xwayland" + tail);
    JAGE_CHECK(list.exit_code == 0 && shot.exit_code == 0 && p::exists(tmp.child("p.png")));
    // the lock went with the refusal: nothing of a window is left behind
    p::FileLock lock;
    JAGE_CHECK(lock.acquire(jage::hub::instance_lock_path(state)));
}
#endif

JAGE_TEST(commands, hub_side_prints_the_two_lines_an_engine_starts_the_hub_with) {
    const jage::test::TempDir tmp("hub-commands-side");
    const p::ProcessResult r = hub({"--hub-side"}, tmp.path());
    j::Value v;
    j::ParseError perror;
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, v, perror) && v.type() == j::Type::Array && v.as_array().size() == 2);
    if (v.type() != j::Type::Array || v.as_array().size() != 2) return;
    const auto words = [](const j::Value& line, const char* key) {
        std::vector<std::string> out;
        for (const j::Value& w : line.find(key)->as_array()) out.push_back(w.as_string());
        return out;
    };
    const j::Value& open = v.as_array()[0];
    const j::Value& add = v.as_array()[1];
    JAGE_CHECK(words(open, "command") == (std::vector<std::string>{"open"}) && open.find("positionals")->as_int() == 0);
    JAGE_CHECK(words(open, "options") == (std::vector<std::string>{"--page", "--project", "--engine"}) && words(open, "flags").empty());
    JAGE_CHECK(words(add, "command") == (std::vector<std::string>{"project", "add"}) && add.find("positionals")->as_int() == 1);
    JAGE_CHECK(words(add, "options") == (std::vector<std::string>{"--engine"}) && words(add, "flags") == (std::vector<std::string>{"--opened"}));
    // open takes every option of its line with exit 0
    const p::ProcessResult opened = hub({"open", "--page", "projects", "--project", tmp.child("Game"), "--engine", "4d3e21267c72", "--headless", "--frames", "1"}, tmp.child("state"));
    JAGE_CHECK(opened.exit_code == 0);
}

JAGE_TEST(commands, plain_and_module_engines_install_list_verify_open_and_remove_separately) {
    const jage::test::TempDir tmp("hub-module-engines");
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = tmp.child("work"), feed = tmp.child("feed");
    const std::string base = "aaaaaaaaaaaa", variant = base + "-m123456abcdef", recording = hubtest::recorded(hubtest::recorded_numbers().back());
    hubtest::Standin plain, modules;
    std::string archive;
    JAGE_CHECK(p::create_directories(work));
    for (const auto& name : {base, variant}) {
        auto& engine = name == base ? plain : modules;
        if (!hubtest::pack_standin(home, name, recording, work, tmp.child("scratch"), feed, engine, archive)) { JAGE_CHECK(false); return; }
        if (name == base) JAGE_CHECK(hub_home({"feed", "add", "local", feed}, state, home).exit_code == 0);
        // the engine library of this pin takes none with modules out of a feed, so that one comes from its archive
        const auto install = name == base ? hub_home({"engine", "install", "--commit", name, "--json"}, state, home) : hub_home({"engine", "install", "--file", archive, "--json"}, state, home);
        JAGE_CHECK(install.exit_code == 0 && install.stdout_text.find(name) != std::string::npos);
    }
    for (const auto& name : {base, variant}) {
        const auto list = hub_home({"engine", "list", "--json"}, state, home);
        JAGE_CHECK(list.exit_code == 0 && list.stdout_text.find("\"" + name + "\"") != std::string::npos);
        JAGE_CHECK(hub_home({"engine", "verify", name, "--json"}, state, home).exit_code == 0);
        const std::string game = p::join(work, name);
        JAGE_CHECK(p::create_directories(game) && p::write_text(p::join(game, "project.json"), R"({"engine":{"version":"0.1.0-dev","commit":")" + name + R"("}})"));
        const auto open = hub_home({"project", "open", game, "--json"}, state, home);
        JAGE_CHECK(open.exit_code == 0 && open.stdout_text.find("\"" + name + "\"") != std::string::npos && editor_started(name == base ? plain : modules));
        JAGE_CHECK(hub_home({"project", "forget", game}, state, home).exit_code == 0);
    }
    JAGE_CHECK(hub_home({"engine", "verify", "aaaaaaa-m123456abcdef"}, state, home).exit_code == 0);
    for (const auto& name : {base, variant}) {
        const auto removed = hub_home({"engine", "remove", name, "--json"}, state, home);
        JAGE_CHECK(removed.exit_code == 0 && !p::exists(p::join(home, name)));
        if (name == base) {
            JAGE_CHECK(hub_home({"engine", "verify", base}, state, home).exit_code == 1);
            JAGE_CHECK(hub_home({"engine", "verify", variant}, state, home).exit_code == 0);
        }
    }
}

JAGE_TEST(commands, project_open_installs_the_engine_the_project_file_names_on_a_machine_without_one) {
    const jage::test::TempDir tmp("hub-commands-named-engine");
    const std::string state = tmp.child("state"), home = tmp.child("home"), feed = tmp.child("feed"), work = tmp.child("w"), recording = hubtest::recorded(hubtest::recorded_numbers().back());
    const std::string first = p::join(work, "Fixture"), second = p::join(work, "Created");
    const auto names = [](const std::string& folder, const std::string& commit) {
        return p::create_directories(folder) && p::write_text(p::join(folder, "project.json"), "{\"engine\": {\"version\": \"0.1.0-dev\", \"commit\": \"" + commit + "\"}}\n");
    };
    JAGE_CHECK(names(first, "aaaaaaaaaaaa") && names(second, "bbbbbbbbbbbb"));
    // without a feed that has it the sentence names the engine and nothing is installed
    p::ProcessResult r = hub_home({"project", "open", first, "--json"}, state, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text.find("aaaaaaaaaaaa") != std::string::npos && r.stdout_text.find("no configured feed offers the engine") != std::string::npos);
    hubtest::Standin a, b;
    std::string archive;
    if (!hubtest::pack_standin(home, "aaaaaaaaaaaa", recording, work, tmp.child("scratch"), feed, a, archive) ||
        !hubtest::pack_standin(home, "bbbbbbbbbbbb", recording, work, tmp.child("scratch"), feed, b, archive)) { JAGE_CHECK(false); return; }
    JAGE_CHECK(hub_home({"feed", "add", "local", feed}, state, home).exit_code == 0 && jage::hub::installed_engines(home).empty());
    // one command installs exactly the engine the file names and opens the project in it; the second project's engine lies beside it
    j::Value v;
    j::ParseError perror;
    r = hub_home({"project", "open", first, "--json"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, v, perror) && v.find("engine")->as_string() == "aaaaaaaaaaaa" && v.find("installed")->as_bool() && editor_started(a));
    JAGE_CHECK(jage::hub::installed_engines(home).size() == 1);
    // --progress streams the install; the last record holds the answer
    r = hub_home({"project", "open", second, "--progress"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && r.stdout_text.find("\"step\"") != std::string::npos && r.stdout_text.find("\"installed\":true") != std::string::npos && editor_started(b));
    r = hub_home({"project", "open", second, "--json"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, v, perror) && v.find("engine")->as_string() == "bbbbbbbbbbbb" && !v.find("installed")->as_bool());
    r = hub_home({"project", "open", first, "--json"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, v, perror) && v.find("engine")->as_string() == "aaaaaaaaaaaa" && !v.find("installed")->as_bool());
    JAGE_CHECK(jage::hub::installed_engines(home).size() == 2);
    // a released version alone names its engine
    const std::string third = p::join(work, "Released");
    hubtest::Standin c;
    JAGE_CHECK(p::create_directories(third) && p::write_text(p::join(third, "project.json"), "{\"engine\": {\"version\": \"1.2.0\"}}\n"));
    JAGE_CHECK(hubtest::pack_standin(home, "cccccccccccc", recording, work, tmp.child("scratch"), feed, c, archive, true, "1.2.0"));
    r = hub_home({"project", "open", third, "--json"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, v, perror) && v.find("engine")->as_string() == "cccccccccccc" && v.find("installed")->as_bool() && editor_started(c));
    // a feed that gives no answer is named
    JAGE_CHECK(names(first, "ddddddd") && p::rename(feed, tmp.child("away")));
    r = hub_home({"project", "open", first}, state, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text.find("a feed gave no answer (local: ") != std::string::npos);
}

JAGE_TEST(commands, a_project_never_opens_by_itself_in_an_engine_it_does_not_name) {
    const jage::test::TempDir tmp("hub-commands-other-engine");
    const std::string state = tmp.child("state"), home = tmp.child("home"), feed = tmp.child("feed"), work = tmp.child("w"), scratch = tmp.child("scratch");
    const std::string recording = hubtest::recorded(hubtest::recorded_numbers().back()), game = p::join(work, "Fixture"), file = p::join(game, "project.json");
    hubtest::Standin a, c, d;
    std::string archive;
    if (!hubtest::install_standin(home, "aaaaaaaaaaaa", recording, work, scratch, true, a) || !hubtest::pack_standin(home, "ccccccc11111", recording, work, scratch, feed, c, archive) ||
        !hubtest::pack_standin(home, "ccccccc22222", recording, work, scratch, feed, d, archive)) { JAGE_CHECK(false); return; }
    JAGE_CHECK(hub_home({"feed", "add", "local", feed}, state, home).exit_code == 0);
    // the installed engine lies in the range; the short commit names two engines of the feed
    JAGE_CHECK(p::create_directories(game) && p::write_text(file, R"({"engine": {"version": "0.1.0-dev", "commit": "ccccccc", "compatible": {"from": "0.1.0-dev", "below": "0.2.0"}}})"));
    const auto editors = [&] { return std::ranges::count_if(hubtest::calls(a), [](const std::vector<std::string>& w) { return !w.empty() && w.front() == "editor"; }); };
    p::ProcessResult r = hub_home({"project", "open", game}, state, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text.find("ccccccc11111") != std::string::npos && r.stdout_text.find("ccccccc22222") != std::string::npos);
    JAGE_CHECK(r.stdout_text.find("--engine aaaaaaaaaaaa") != std::string::npos);
    // offline: the feed may hold the named engine, so the reason is that it gave no answer
    JAGE_CHECK(p::rename(feed, tmp.child("away")));
    r = hub_home({"project", "open", game, "--json"}, state, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text.find("a feed gave no answer (local: ") != std::string::npos && r.stdout_text.find("--engine aaaaaaaaaaaa") != std::string::npos);
    const jage::hub::PackageEngine packages = jage::hub::package_engine(state, home, game);
    JAGE_CHECK(packages.refusal.find("the engine 0.1.0-dev (ccccccc) of ") != std::string::npos && packages.refusal.find("is not installed") != std::string::npos);
    JAGE_CHECK(editors() == 0 && jage::hub::installed_engines(home).size() == 1);
    // the person's choice opens it and the answer says which engine the file names
    r = hub_home({"project", "open", game, "--engine", "aaaaaaaaaaaa", "--json"}, state, home);
    j::Value v;
    j::ParseError perror;
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, v, perror) && v.find("engine")->as_string() == "aaaaaaaaaaaa" && v.find("named")->as_string() == "0.1.0-dev (ccccccc)" && editor_started(a));
}

JAGE_TEST(commands, project_lists_adds_forgets_and_opens_with_the_sentence_and_exit_1_on_a_refusal) {
    const jage::test::TempDir tmp("hub-commands-project");
    // the project folder holds a space, an umlaut and CJK characters: it travels through the command line, the list and the editor start
    const std::string work = tmp.child("Projekte/\xC3\x9C" "ber Spiel \xE6\x97\xA5\xE6\x9C\xAC");
    const std::string state = tmp.child("state"), home = tmp.child("home"), game = p::join(work, "Fixture"), plain = p::join(work, "Plain");
    JAGE_CHECK(p::create_directories(game) && p::write_text(p::join(game, "project.json"), "{}\n") && p::create_directories(plain));
    p::ProcessResult r = hub_home({"project", "list", "--json"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && r.stdout_text == "{\n  \"projects\": []\n}\n");
    // usage errors exit 2; add ignores an option it does not know with a log line, as the engine's line may carry a newer one
    JAGE_CHECK(hub_home({"project", "list", "--all"}, state, home).exit_code == 2 && hub_home({"project", "open"}, state, home).exit_code == 2);
    JAGE_CHECK(hub_home({"project", "rename", game}, state, home).exit_code == 2);
    r = hub_home({"project", "add", plain}, state, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text == p::normalize(plain) + " holds no project.json: it is no JAGE project\n");
    // a word of --engine that is no commit is refused on one line, its line break shown as a space
    r = hub_home({"project", "add", game, "--engine", "4d3e\nforged line"}, state, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text == "--engine names no engine commit (7 to 40 hex digits): 4d3e?forged?line\n");
    r = hub_home({"project", "add", game, "--engine", "4d3e21267c72", "--template", "fps", "--opened", "--json"}, state, home);
    j::Value v;
    j::ParseError perror;
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, v, perror) && v.find("name") != nullptr && v.find("name")->as_string() == "Fixture");
    JAGE_CHECK(v.find("commit") != nullptr && v.find("commit")->as_string() == "4d3e21267c72" && v.find("opened")->as_int() > 0 && !v.find("engine_installed")->as_bool());
    JAGE_CHECK(v.find("folder")->as_string() == p::resolved_path(game));
    JAGE_CHECK(read_log(state).find("info hub: project add: ignored --template fps, which this JAGE Hub does not know") != std::string::npos);
    // the engine the entry names is not installed: open names it and starts nothing
    r = hub_home({"project", "open", game}, state, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text.starts_with("the engine 4d3e21267c72 of ") && r.stdout_text.find("is not installed") != std::string::npos);
    // with an installed engine, open --engine starts its editor on the folder, the path one unchanged word
    hubtest::Standin standin;
    if (!hubtest::install_standin(home, "aaaaaaaaaaaa", hubtest::recorded(hubtest::recorded_numbers().back()), work, tmp.child("scratch"), true, standin)) {
        JAGE_CHECK(false);
        return;
    }
    r = hub_home({"project", "open", game, "--engine", "aaaaaaa", "--json"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, v, perror) && v.find("engine")->as_string() == "aaaaaaaaaaaa" && v.find("pid")->as_int() > 0);
    JAGE_CHECK(v.find("project")->as_string() == p::resolved_path(game) && editor_started(standin));
    const std::vector<std::vector<std::string>> started = hubtest::calls(standin);
    JAGE_CHECK(!started.empty() && started.back().size() >= 2 && started.back()[1] == p::resolved_path(game));
    // the list: a missing folder and an engine that is not installed, as text and as JSON; a name with an escape sequence and a line break
    // reaches the terminal cleaned, one line per entry
    JAGE_CHECK(jage::hub::record_project(state, jage::hub::ProjectEntry{p::join(work, "Gone"), "Gone\x1b[2J\nforged", "0.1.0", "dddddddddddd", 1}));
    r = hub_home({"project", "list"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && r.stdout_text.find('\x1b') == std::string::npos && r.stdout_text.find("Gone\xEF\xBF\xBD[2J forged  ") == 0);
    JAGE_CHECK(r.stdout_text.find("\nFixture  " + p::resolved_path(game) + "  ") != std::string::npos && r.stdout_text.find("  0.1.0  missing\n") != std::string::npos);
    JAGE_CHECK(std::count(r.stdout_text.begin(), r.stdout_text.end(), '\n') == 2);
    r = hub_home({"project", "list", "--json"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, v, perror) && v.find("projects")->as_array().size() == 2);
    if (v.find("projects") != nullptr && v.find("projects")->as_array().size() == 2) {
        const j::Value& gone = v.find("projects")->as_array()[0];
        const j::Value& fixture = v.find("projects")->as_array()[1];
        JAGE_CHECK(gone.find("missing")->as_bool() && !gone.find("engine_installed")->as_bool());
        JAGE_CHECK(!fixture.find("missing")->as_bool() && fixture.find("engine_installed")->as_bool() && fixture.find("commit")->as_string() == "aaaaaaaaaaaa");
    }
    r = hub_home({"project", "forget", game, "--json"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, v, perror) && v.find("forgotten")->as_string() == p::resolved_path(game));
    r = hub_home({"project", "forget", game}, state, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text == p::normalize(game) + " is not in the project list\n");
}

JAGE_TEST(commands, template_list_and_project_new_are_the_engines_with_the_entry_and_the_editor_beside) {
    const jage::test::TempDir tmp("hub-commands-new");
    // the location holds a space and characters outside ASCII: it reaches the engine as one word on every system
    const std::string work = p::resolved_path(tmp.path()) + "/Projekte \xE6\x97\xA5\xE6\x9C\xAC";
    const std::string state = tmp.child("state"), home = tmp.child("home"), pocket = work + "/Meine Spiele \xC3\x9C/Pocket";
    JAGE_CHECK(p::create_directories(work));
    hubtest::Standin a, d;
    const std::string recording = hubtest::recorded(hubtest::recorded_numbers().back());
    if (!hubtest::install_standin(home, "aaaaaaaaaaaa", recording, work, tmp.child("scratch"), true, a) ||
        !hubtest::install_standin(home, "dddddddddddd", hubtest::recorded("before"), work, tmp.child("scratch"), false, d)) {
        JAGE_CHECK(false);
        return;
    }
    // template list: the engine's JSON unchanged, the text one line per template; an engine before the contract names the first one with it
    p::ProcessResult r = hub_home({"template", "list", "--json"}, state, home);
    std::string engine_text = hubtest::run_stdout(recording, "templates", 0), engine_folder = a.engine;
    std::replace(engine_folder.begin(), engine_folder.end(), '\\', '/');
    for (std::size_t at = engine_text.find("{engine}"); at != std::string::npos; at = engine_text.find("{engine}", at)) engine_text.replace(at, 8, engine_folder);
    j::Value v, engine_json;
    j::ParseError perror;
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, v, perror) && j::parse(engine_text, engine_json, perror));
    JAGE_CHECK(j::write(v) == j::write(engine_json));
    r = hub_home({"template", "list"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && r.stdout_text.starts_with("engine 0.1.0-dev (aaaaaaaaaaaa)\n") && r.stdout_text.find("\n2d  ") != std::string::npos);
    // a template made for Android: its line names the platform
    const std::string phone = tmp.child("recording-c");
    JAGE_CHECK(hubtest::copy_recording(recording, phone) && hubtest::rewrite_stdout(phone, "templates", "{\"templates\": [{\"id\": \"phone\", \"title\": \"Phone\", \"description\": \"\", \"order\": 10,"
                                                                                                        " \"tags\": [], \"platforms\": [\"android\"], \"thumbnail\": \"\", \"builtin\": false}]}\n", 0));
    hubtest::Standin c;
    JAGE_CHECK(hubtest::install_standin(home, "cccccccccccc", phone, work, tmp.child("scratch-c"), false, c));
    r = hub_home({"template", "list", "--engine", "ccccccc"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && r.stdout_text.find("\nphone  ") != std::string::npos && r.stdout_text.find("(made for android)") != std::string::npos);
    r = hub_home({"template", "list", "--engine", "ddddddd"}, state, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text == "engine 0.1.0-dev (dddddddddddd) " + jage::hub::needs_engine("contract") + "\n");
    JAGE_CHECK(hub_home({"template", "show"}, state, home).exit_code == 2 && hub_home({"template", "list", "--all"}, state, home).exit_code == 2);
    // project new: usage errors exit 2
    JAGE_CHECK(hub_home({"project", "new", "Pocket", "--template", "2d"}, state, home).exit_code == 2);
    JAGE_CHECK(hub_home({"project", "new", "Pocket", "--folder", pocket}, state, home).exit_code == 2);
    JAGE_CHECK(hub_home({"project", "new", "--folder", pocket, "--template", "2d"}, state, home).exit_code == 2);
    // the engine's refusal is the last line, exit 1, and no entry
    r = hub_home({"project", "new", "2 fast", "--folder", work + "/Refused", "--template", "game"}, state, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text.starts_with("a project name is letters, digits and underscores") && !p::exists(work + "/Refused"));
    // made by the engine, listed, and with --open its editor started with the template and the time of the command
    r = hub_home({"project", "new", "Pocket", "--folder", pocket, "--template", "2d", "--open", "--json"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, v, perror) && v.find("project")->as_string() == p::resolved_path(pocket));
    JAGE_CHECK(v.find("name")->as_string() == "Pocket" && v.find("template")->as_string() == "2d" && v.find("engine")->as_string() == "aaaaaaaaaaaa" && v.find("pid")->as_int() > 0);
    JAGE_CHECK(p::exists(p::join(pocket, "project.json")) && editor_started(a));
    const std::vector<std::string> editor = hubtest::calls(a).back();
    JAGE_CHECK(editor.size() == 6 && editor[1] == p::resolved_path(pocket) && editor[2] == "--created-from" && editor[3] == "2d" && editor[4] == "--started-at");
    r = hub_home({"project", "list", "--json"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, v, perror) && v.find("projects")->as_array().size() == 1);
    if (v.find("projects") != nullptr && v.find("projects")->as_array().size() == 1) JAGE_CHECK(v.find("projects")->as_array()[0].find("name")->as_string() == "Pocket");
    // a folder that is not a full path is refused by its form before an engine runs: never resolved against a folder of the Hub
    const std::size_t calls_before = hubtest::calls(a).size();
    const std::string relative = p::host_path_form() == p::PathForm::Windows ? "C:Games" : "Games";
    r = hub_home({"project", "new", "Pocket", "--folder", relative, "--template", "2d"}, state, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text.starts_with(relative + " is ") && r.stdout_text.find("choose the folder by its full path") != std::string::npos);
    JAGE_CHECK(hubtest::calls(a).size() == calls_before);
    // an engine whose editor does not start (its program is gone after jage new): the project stands, so the command says it was made,
    // names the editor on a line of its own and exits 0
    const std::string no_editor = tmp.child("no-editor");
    JAGE_CHECK(hubtest::copy_recording(recording, no_editor) && hubtest::answer_as(no_editor, "bbbbbbbbbbbb"));
    j::Value news;
    JAGE_CHECK(hubtest::read_json(p::join(no_editor, "new.json"), news) && news.find("runs") != nullptr);
    if (news.find("runs") != nullptr)
        for (std::size_t i = 0; i < news.find("runs")->as_array().size(); ++i)
            if (news.find("runs")->as_array()[i].find("files") != nullptr) JAGE_CHECK(hubtest::set_run_member(no_editor, "new", i, "gone_after", j::Value(true)));
    hubtest::Standin b;
    JAGE_CHECK(hubtest::install_standin(home, "bbbbbbbbbbbb", no_editor, work, tmp.child("scratch-b"), false, b));
    const std::string program_b = jage::hub::EngineClient::program_of(home, "bbbbbbbbbbbb");
    r = hub_home({"project", "new", "Pocket", "--folder", pocket, "--template", "2d", "--engine", "bbbbbbb", "--open", "--json"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, v, perror) && v.find("pid") != nullptr && v.find("pid")->as_int() == 0);
    JAGE_CHECK(v.find("open_refusal") != nullptr && !v.find("open_refusal")->as_string().empty());
    JAGE_CHECK(p::rename(program_b + ".gone", program_b));
    r = hub_home({"project", "new", "Pocket", "--folder", pocket, "--template", "2d", "--engine", "bbbbbbb", "--open"}, state, home);
    const std::string made = "created Pocket in " + p::resolved_path(pocket) + " from the template 2d with engine 0.1.0-dev (bbbbbbbbbbbb)\n";
    JAGE_CHECK(r.exit_code == 0 && r.stdout_text.starts_with(made) && r.stdout_text.substr(made.size()).starts_with("its editor did not start: "));
    JAGE_CHECK(std::count(r.stdout_text.begin(), r.stdout_text.end(), '\n') == 2);
}

// The public source on the console: there in a fresh home, away after a removal, back with --public; a scripted run does not add it.
JAGE_TEST(commands, feed_lists_the_public_source_of_a_fresh_home_and_remove_and_add_public_decide_about_it) {
    const jage::test::TempDir tmp("hub-commands-public");
    const std::string state = tmp.child("state"), home = tmp.child("home");
    JAGE_CHECK(p::create_directories(home));
    hubtest::Env source;
    source.set("JAGE_HUB_TEST_SOURCE", "https://downloads.example.invalid");
    const std::string line = "jage: https://downloads.example.invalid, the public source of the open engine\n";
    JAGE_CHECK(hub_home({"feed", "list"}, state, home, true).stdout_text.find("downloads.example.invalid") == std::string::npos);
    p::ProcessResult r = hub_home({"feed", "list"}, state, home);
    if (r.stdout_text != line) std::printf("    %s%s", r.stdout_text.c_str(), r.stderr_text.c_str());
    JAGE_CHECK(r.exit_code == 0 && r.stdout_text == line);
    JAGE_CHECK(hub_home({"feed", "remove", "jage"}, state, home).exit_code == 0);
    JAGE_CHECK(hub_home({"feed", "list"}, state, home).stdout_text.find("downloads.example.invalid") == std::string::npos);
    r = hub_home({"feed", "add", "--public", "--json"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && r.stdout_text.find("\"public\"") != std::string::npos && r.stdout_text.find("\"jage\"") != std::string::npos);
    JAGE_CHECK(hub_home({"feed", "list"}, state, home).stdout_text == line);
    JAGE_CHECK(hub_home({"feed", "add", "--public", "other"}, state, home).exit_code == 2);
}

JAGE_TEST(commands, engine_install_takes_an_engine_from_a_configured_feed_with_its_progress_records) {
    const jage::test::TempDir tmp("hub-commands-engine");
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = tmp.child("w"), scratch = tmp.child("scratch"), feed = tmp.child("feed");
    hubtest::Standin c;
    std::string archive, error;
    JAGE_CHECK(p::create_directories(work));
    if (!hubtest::pack_standin(home, "cccccccccccc", hubtest::recorded(hubtest::recorded_numbers().back()), work, scratch, feed, c, archive) ||
        !jage::build::add_feed_source(home, jage::build::FeedSource{"local", feed, {}, {}}, error)) {
        std::printf("    %s\n", error.c_str());
        JAGE_CHECK(false);
        return;
    }
    JAGE_CHECK(hub_home({"engine", "install"}, state, home).exit_code == 2 && hub_home({"engine", "remove"}, state, home).exit_code == 2);
    p::ProcessResult r = hub_home({"engine", "install", "--commit", "not-a-commit"}, state, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text == "engine install failed: --commit names no engine commit (7 to 40 hex digits): not-a-commit\n");
    r = hub_home({"engine", "install", "--commit", "dddddddddddd"}, state, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text == "engine install failed: no configured feed offers the engine dddddddddddd for this system\n");
    // with --progress every line is one record, the last the result
    r = hub_home({"engine", "install", "--commit", "ccccccc", "--feed", "local", "--progress"}, state, home);
    std::vector<std::string> lines;
    for (std::size_t at = 0; at < r.stdout_text.size();) {
        const std::size_t end = std::min(r.stdout_text.find('\n', at), r.stdout_text.size());
        lines.push_back(r.stdout_text.substr(at, end - at));
        at = end + 1;
    }
    j::Value last;
    j::ParseError perror;
    JAGE_CHECK(r.exit_code == 0 && lines.size() >= 2 && lines.front().find("\"progress\"") != std::string::npos && j::parse(lines.back(), last, perror));
    JAGE_CHECK(last.find("ok") != nullptr && last.find("ok")->as_bool() && last.find("result")->find("commit")->as_string() == "cccccccccccc");
    JAGE_CHECK(jage::hub::find_engine(jage::hub::installed_engines(home), "cccccccccccc") != nullptr);
    // --file installs an archive a person chose, from no configured feed; a file that is not there is refused, --file with --feed is a usage error
    hubtest::Standin e;
    std::string chosen;
    JAGE_CHECK(hubtest::pack_standin(home, "eeeeeeeeeeee", hubtest::recorded(hubtest::recorded_numbers().back()), work, tmp.child("scratch-e"), tmp.child("chosen"), e, chosen));
    JAGE_CHECK(hub_home({"engine", "install", "--file", chosen, "--feed", "local"}, state, home).exit_code == 2);
    r = hub_home({"engine", "install", "--file", tmp.child("none.jageexport")}, state, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text == "engine install failed: there is no engine archive " + tmp.child("none.jageexport") + "\n");
    r = hub_home({"engine", "install", "--file", chosen, "--json"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, last, perror) && last.find("commit") != nullptr && last.find("commit")->as_string() == "eeeeeeeeeeee");
    JAGE_CHECK(jage::hub::find_engine(jage::hub::installed_engines(home), "eeeeeeeeeeee") != nullptr);
}

namespace {

// The lines of a --progress run: each one record, the last the result.
std::vector<std::string> record_lines(const std::string& text) {
    std::vector<std::string> lines;
    for (std::size_t at = 0; at < text.size();) {
        const std::size_t end = std::min(text.find('\n', at), text.size());
        lines.push_back(text.substr(at, end - at));
        at = end + 1;
    }
    return lines;
}

}  // namespace

JAGE_TEST(commands, engine_list_use_verify_and_remove_act_on_the_engine_a_commit_names) {
    const jage::test::TempDir tmp("hub-commands-engines");
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = tmp.child("w"), scratch = tmp.child("scratch");
    const std::string recording = hubtest::recorded(hubtest::recorded_numbers().back());
    hubtest::Standin a, b, d;
    JAGE_CHECK(p::create_directories(work));
    // the engine before the contract names itself with an escape sequence and a right-to-left override
    const std::string before = tmp.child("before"), hostile = "jage 0.1.0-dev\x1b[31m\xE2\x80\xAE" "reverse (editor profile)\n";
    JAGE_CHECK(hubtest::copy_recording(hubtest::recorded("before"), before) && hubtest::rewrite_stdout(before, "version", hostile, 0));
    if (!hubtest::install_standin(home, "aaaaaaaaaaaa", recording, work, scratch, true, a) || !hubtest::install_standin(home, "dddddddddddd", before, work, scratch, false, d)) {
        JAGE_CHECK(false);
        return;
    }
    // the list: each engine with its start check, the one before the contract as such; no feed, so nothing is read
    p::ProcessResult r = hub_home({"engine", "list", "--json"}, state, home);
    j::Value v;
    j::ParseError perror;
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, v, perror) && v.find("engines") != nullptr && v.find("engines")->as_array().size() == 2);
    if (v.find("engines") != nullptr && v.find("engines")->as_array().size() == 2) {
        const j::Value& first = v.find("engines")->as_array()[0];
        const j::Value& second = v.find("engines")->as_array()[1];
        JAGE_CHECK(first.find("commit")->as_string() == "aaaaaaaaaaaa" && first.find("current")->as_bool() && first.find("contract")->find("reading")->as_string() == "contract");
        JAGE_CHECK(first.find("contract")->find("major")->as_int() == 1 && second.find("contract")->find("reading")->as_string() == "before-hub");
        JAGE_CHECK(v.find("feeds")->as_array().empty() && v.find("update")->type() == j::Type::Null);
    }
    r = hub_home({"engine", "list"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && r.stdout_text.find("0.1.0-dev aaaaaaaaaaaa ") == 0 && r.stdout_text.find(", contract " + hubtest::recorded_numbers().back() + ", current\n") != std::string::npos);
    JAGE_CHECK(r.stdout_text.find("\n0.1.0-dev dddddddddddd ") != std::string::npos && r.stdout_text.find("built before JAGE Hub (jage 0.1.0-dev") != std::string::npos);
    for (const std::vector<std::string_view>& line : {std::vector<std::string_view>{"engine", "list"}, std::vector<std::string_view>{"engine", "list", "--json"}}) {
        const std::string out = hub_home(line, state, home).stdout_text;
        JAGE_CHECK(out.find('\x1b') == std::string::npos && out.find("\\u001b") == std::string::npos && out.find("\xE2\x80\xAE") == std::string::npos && out.find("reverse") != std::string::npos);
    }
    // a prefix that names two engines is refused with both, by every command that takes one
    if (!hubtest::install_standin(home, "aaaaaaabbbbb", recording, work, scratch, false, b)) JAGE_CHECK(false);
    for (const char* sub : {"use", "remove", "verify"}) {
        r = hub_home({"engine", sub, "aaaaaaa"}, state, home);
        JAGE_CHECK(r.exit_code == 1 && r.stdout_text == "engine " + std::string(sub) + " failed: the commit aaaaaaa names 2 installed engines: aaaaaaaaaaaa and aaaaaaabbbbb\n");
    }
    r = hub_home({"project", "open", work, "--engine", "aaaaaaa"}, state, home, true);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text.find("the commit aaaaaaa names 2 installed engines: aaaaaaaaaaaa and aaaaaaabbbbb") != std::string::npos);
    JAGE_CHECK(jage::hub::find_engine(jage::hub::installed_engines(home), "aaaaaaaaaaaa") != nullptr && jage::hub::find_engine(jage::hub::installed_engines(home), "aaaaaaabbbbb") != nullptr);
    r = hub_home({"engine", "remove", "aaaaaaab"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && jage::hub::find_engine(jage::hub::installed_engines(home), "aaaaaaabbbbb") == nullptr);
    // use by a prefix switches the current engine
    r = hub_home({"engine", "use", "ddddddd", "--json"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, v, perror) && v.find("commit")->as_string() == "dddddddddddd" && v.find("current")->as_bool());
    JAGE_CHECK(jage::hub::find_engine(jage::hub::installed_engines(home), "dddddddddddd")->current);
    r = hub_home({"engine", "use", "1234567"}, state, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text.starts_with("engine use failed: "));
    // verify: an untouched engine verifies; a changed file is named and the exit is 1
    r = hub_home({"engine", "verify", "aaaaaaaaaaaa", "--json"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, v, perror) && v.find("mismatches")->as_array().empty() && std::to_string(v.find("contract")->find("major")->as_int()) + "." + std::to_string(v.find("contract")->find("minor")->as_int()) == hubtest::recorded_numbers().back());
    std::string text;
    JAGE_CHECK(p::read_text(p::join(a.engine, "bin/standin.json"), text) && p::write_text(p::join(a.engine, "bin/standin.json"), text + "\n"));
    r = hub_home({"engine", "verify", "aaaaaaaaaaaa", "--json"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, v, perror) && v.find("mismatches")->as_array().size() == 1);
    r = hub_home({"engine", "verify", "aaaaaaaaaaaa"}, state, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text.find("standin.json") != std::string::npos && r.stdout_text.ends_with(" does not verify\n"));
    // remove: a usage error without a commit, the library's sentence for one that is not there, the folder gone for one that is
    JAGE_CHECK(hub_home({"engine", "verify"}, state, home).exit_code == 2 && hub_home({"engine", "use", "a", "b"}, state, home).exit_code == 2);
    r = hub_home({"engine", "remove", "1234567"}, state, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text.starts_with("engine remove failed: the engine 1234567 is not installed in "));
    // an editor a Hub process started from the engine runs: its files stay, and the sentence names the editor's process
    const std::uint32_t me = p::current_process_id();
    JAGE_CHECK(jage::hub::record_editor(state, jage::hub::EditorRecord{"aaaaaaaaaaaa", p::join(work, "Game"), me, {}}));
    r = hub_home({"engine", "remove", "aaaaaaa"}, state, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text == "engine remove failed: engine 0.1.0-dev aaaaaaaaaaaa runs the editor of " + p::join(work, "Game") + " (process " + std::to_string(me) +
                                                     "): close that editor, then remove the engine\n");
    JAGE_CHECK(jage::hub::find_engine(jage::hub::installed_engines(home), "aaaaaaaaaaaa") != nullptr);
    // the same id with another start time is another process: the engine goes
    JAGE_CHECK(p::write_text(p::join(state, "editors.json"), R"({"format":"jage-hub-editors","version":1,"editors":[{"commit":"aaaaaaaaaaaa","project":"/g","pid":)" + std::to_string(me) + R"(,"started":"1"}]})"));
    r = hub_home({"engine", "remove", "aaaaaaa", "--json"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, v, perror) && v.find("removed")->as_string() == "aaaaaaaaaaaa" && !v.find("was_current")->as_bool());
    JAGE_CHECK(jage::hub::find_engine(jage::hub::installed_engines(home), "aaaaaaaaaaaa") == nullptr && !p::exists(p::join(home, "aaaaaaaaaaaa")));
}

namespace {

#if defined(_WIN32)
constexpr std::string_view kLauncherName = "jage.exe";
#else
constexpr std::string_view kLauncherName = "jage";
#endif

// The link of a home an engine or Hub of before the selection file wrote: relative on POSIX, a junction to the full path on Windows.
bool link_current(const std::string& home, const std::string& commit) {
#if defined(_WIN32)
    return p::create_directory_link(p::join(p::join(home, commit), "engine"), p::join(home, "current"));
#else
    return p::create_directory_link(commit + "/engine", p::join(home, "current"));
#endif
}

std::string current_of(const std::string& state, const std::string& home) {
    j::Value v;
    j::ParseError perror;
    if (!j::parse(hub_home({"engine", "list", "--json"}, state, home).stdout_text, v, perror) || v.find("engines") == nullptr) return "unreadable";
    for (const j::Value& e : v.find("engines")->as_array())
        if (e.find("current") != nullptr && e.find("current")->as_bool()) return e.find("commit")->as_string();
    return "";
}

}  // namespace

JAGE_TEST(commands, jage_feed_install_selects_and_verifies_the_signed_engine_identity) {
    namespace b = jage::build;
    const jage::test::TempDir tmp("jage-feed");
    const std::string state = tmp.child("state"), home = tmp.child("home"), feed = tmp.child("feed"), archive = tmp.child("engine.jageexport");
    b::ExportManifest m;
    m.kind = "engine";
    m.engine_version = "0.1.0-dev";
    m.engine_commit = "4b5a12656551";
    m.system = jage::core::build_platform();
    m.platform = m.system.substr(0, m.system.find('-'));
    m.display_name = m.platform;
    m.family = "desktop";
    m.graphics = "none";
    m.hosts = {m.platform};
    m.components = {"engine"};
    m.access = "public";
    // The feed layout is independent of the package reader linked into the Hub.
    const std::string path = "engine/share/jage/engine.json";
    const std::string id = R"({"format":"jage-engine","commit":")" + m.engine_commit + R"("})";
    hubtest::Standin engine;
    JAGE_CHECK(hubtest::make_standin(tmp.child("source"), hubtest::recorded(hubtest::recorded_numbers().back()), tmp.path(), engine));
    std::vector<b::ZipEntry> entries{{"engine/bin/" + std::string(kLauncherName), {}, false, true}, {"engine/bin/standin.json", {}}, {path, {id.begin(), id.end()}}};
    JAGE_CHECK(p::read_file(engine.program, entries[0].data) && p::read_file(p::join(p::join(engine.engine, "bin"), "standin.json"), entries[1].data));
    for (const b::ZipEntry& file : entries)
        m.files.push_back(b::ExportFile{file.name, file.data.size(), jage::core::sha256(file.data).hex(), "engine", file.executable});
    const std::string manifest = b::write_export_manifest(m);
    const std::vector<std::uint8_t> bytes(manifest.begin(), manifest.end());
    const std::string sig = b::export_development_key(m.kind, m.access).sign_hex(bytes) + " public\n";
    entries.push_back({std::string(b::kArchiveNames.manifest), bytes});
    entries.push_back({std::string(b::kArchiveNames.signature), {sig.begin(), sig.end()}});
    std::vector<std::uint8_t> zip;
    std::vector<b::FeedEntry> added;
    const std::string archives[] = {archive};
    std::string error;
    if (!b::write_zip(entries, zip, error) || !p::write_file(archive, zip) || !b::add_to_feed(feed, archives, {}, 0, added, error) ||
        !b::add_feed_source(home, b::FeedSource{"relay", feed, {}, {}}, error)) {
        std::printf("    %s\n", error.c_str());
        JAGE_CHECK(false);
        return;
    }
    const auto install = hub_home({"engine", "install", "--commit", m.engine_commit, "--feed", "relay", "--use", "--json"}, state, home);
    if (install.exit_code != 0) std::printf("    %s%s\n", install.stdout_text.c_str(), install.stderr_text.c_str());
    j::Value answer;
    j::ParseError parse_error;
    JAGE_CHECK(install.exit_code == 0 && j::parse(install.stdout_text, answer, parse_error) && answer.find("current") && answer.find("current")->as_bool() &&
               answer.find("contract") && answer.find("contract")->find("reading") && answer.find("contract")->find("reading")->as_string() == "contract");
    std::string installed;
    JAGE_CHECK(p::read_text(p::join(p::join(home, m.engine_commit), path), installed) && installed == id);
    const std::string bin = p::join(p::join(home, "current"), "bin");
    JAGE_CHECK(p::is_regular_file(p::join(bin, kLauncherName)));
    JAGE_CHECK(current_of(state, home) == m.engine_commit);
    JAGE_CHECK(hub_home({"engine", "verify", m.engine_commit}, state, home).exit_code == 0);
}

JAGE_TEST(commands, the_current_engine_reads_in_the_selection_form_and_the_link_form_and_use_writes_the_selection_with_the_hubs_launcher) {
    const jage::test::TempDir tmp("hub-commands-current");
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = tmp.child("w"), scratch = tmp.child("scratch");
    const std::string recording = hubtest::recorded(hubtest::recorded_numbers().back());
    const std::string current = p::join(home, "current"), launcher = p::join(p::join(current, "bin"), kLauncherName);
    hubtest::Standin a, b, c;
    JAGE_CHECK(p::create_directories(work));
    if (!hubtest::install_standin(home, "aaaaaaaaaaaa", recording, work, scratch, true, a) || !hubtest::install_standin(home, "bbbbbbbbbbbb", recording, work, scratch, false, b) ||
        !hubtest::install_standin(home, "cccccccccccc", recording, work, scratch, false, c, false)) {
        JAGE_CHECK(false);
        return;
    }
    // the selection form an engine of main writes: a folder with `selected` and the launcher
    std::string selected;
    JAGE_CHECK(!p::is_link(current) && p::read_text(p::join(current, "selected"), selected) && selected.starts_with("aaaaaaaaaaaa/engine") && p::is_regular_file(launcher));
    JAGE_CHECK(current_of(state, home) == "aaaaaaaaaaaa");
    // the link form of an earlier home still names its current engine
    JAGE_CHECK(p::remove_directory(current) && link_current(home, "bbbbbbbbbbbb") && p::is_link(current));
    JAGE_CHECK(current_of(state, home) == "bbbbbbbbbbbb");
    // use of an engine without a launcher over the link: the selection form, with the launcher beside the Hub's own program
    const p::ProcessResult r = hub_home({"engine", "use", "cccccccccccc"}, state, home);
    JAGE_CHECK(r.exit_code == 0);
    std::vector<std::uint8_t> placed, hubs;
    const std::string beside = p::join(std::string(p::parent_path(HUB_PROGRAM)), std::string(p::file_name(LAUNCHER_PROGRAM)));
    JAGE_CHECK(!p::is_link(current) && p::read_text(p::join(current, "selected"), selected) && selected.starts_with("cccccccccccc/engine"));
    std::vector<std::uint8_t> built;
    JAGE_CHECK(p::read_file(launcher, placed) && p::read_file(beside, hubs) && p::read_file(LAUNCHER_PROGRAM, built) && !placed.empty() && placed == hubs && placed == built);
    JAGE_CHECK(current_of(state, home) == "cccccccccccc");
    // install --use of an engine without a launcher over the link takes the same way
    hubtest::Standin d;
    std::string archive, error;
    const std::string feed = tmp.child("feed");
    JAGE_CHECK(hubtest::pack_standin(home, "dddddddddddd", recording, work, scratch, feed, d, archive, false) &&
               jage::build::add_feed_source(home, jage::build::FeedSource{"local", feed, {}, {}}, error));
    JAGE_CHECK(p::remove_directory(current) && link_current(home, "bbbbbbbbbbbb") && p::is_link(current));
    const p::ProcessResult i = hub_home({"engine", "install", "--commit", "dddddddddddd", "--use"}, state, home);
    if (i.exit_code != 0) std::printf("    %s\n", i.stdout_text.c_str());
    JAGE_CHECK(i.exit_code == 0 && !p::is_link(current) && p::read_text(p::join(current, "selected"), selected) && selected.starts_with("dddddddddddd/engine"));
    JAGE_CHECK(p::read_file(launcher, placed) && placed == built && current_of(state, home) == "dddddddddddd");
}

// Bug: the step ended with the result line, so an export install that failed after it counted as installed.
JAGE_TEST(commands, an_export_install_that_fails_after_its_result_is_a_failed_platform) {
    const jage::test::TempDir tmp("hub-commands-late-failure");
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = tmp.child("w"), feed = tmp.child("feed"), copy = tmp.child("recording");
    JAGE_CHECK(p::create_directories(work) && hubtest::copy_recording(hubtest::recorded(hubtest::recorded_numbers().back()), copy));
    // in place of the recorded runs, one of which answers the same command with exit 0
    JAGE_CHECK(hubtest::add_run(copy, "export.install.progress", {"export", "install", "linux", "--progress"}, hubtest::run_stdout(copy, "export.install.progress", 0), 3, "hang_after_ms", 1000));
    hubtest::Standin c;
    std::string archive, error;
    if (!hubtest::pack_standin(home, "cccccccccccc", copy, work, tmp.child("scratch"), feed, c, archive) || !jage::build::add_feed_source(home, jage::build::FeedSource{"local", feed, {}, {}}, error)) {
        std::printf("    %s\n", error.c_str());
        JAGE_CHECK(false);
        return;
    }
    const p::ProcessResult r = hub_home({"engine", "install", "--commit", "cccccccccccc", "--platform", "linux", "--json"}, state, home);
    j::Value v;
    j::ParseError perror;
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, v, perror) && v.find("platforms") != nullptr && v.find("platforms")->as_array().size() == 1);
    if (v.find("platforms") == nullptr || v.find("platforms")->as_array().size() != 1) return;
    const j::Value& step = v.find("platforms")->as_array()[0];
    std::printf("    %s: %s\n", step.find("state")->as_string().c_str(), step.find("detail")->as_string().c_str());
    JAGE_CHECK(step.find("state")->as_string() == "failed" && step.find("detail")->as_string().ends_with("wrote its result and ended with exit code 3"));
}

JAGE_TEST(commands, engine_install_with_platforms_installs_their_export_packages_and_a_tampered_archive_installs_nothing) {
    const jage::test::TempDir tmp("hub-commands-platforms");
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = tmp.child("w"), scratch = tmp.child("scratch");
    // a feed folder whose name is not ASCII
    const std::string feed = tmp.child("F\xC3\xAB" "ed \xC3\x96rdner"), copy = tmp.child("recording");
    JAGE_CHECK(p::create_directories(work) && hubtest::copy_recording(hubtest::recorded(hubtest::recorded_numbers().back()), copy));
    JAGE_CHECK(hubtest::add_run(copy, "hub-export-linux", {"export", "install", "linux", "--progress"}, hubtest::run_stdout(copy, "export.install.progress", 0), 0));
    hubtest::Standin c, e;
    std::string archive, error;
    if (!hubtest::pack_standin(home, "cccccccccccc", copy, work, scratch, feed, c, archive) || !hubtest::pack_standin(home, "eeeeeeeeeeee", copy, work, scratch, feed, e, archive) ||
        !jage::build::add_feed_source(home, jage::build::FeedSource{"local", feed, {}, {}}, error)) {
        std::printf("    %s\n", error.c_str());
        JAGE_CHECK(false);
        return;
    }
    p::ProcessResult r = hub_home({"engine", "install", "--commit", "cccccccccccc", "--platform", "-x"}, state, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text == "engine install failed: --platform names no platform: -x\n" && !p::exists(p::join(home, "cccccccccccc")));
    // each platform's package is installed by the new engine as its own step; one the engine refuses fails alone
    r = hub_home({"engine", "install", "--commit", "cccccccccccc", "--platform", "linux", "--platform", "ios", "--progress"}, state, home);
    const std::vector<std::string> lines = record_lines(r.stdout_text);
    j::Value last;
    j::ParseError perror;
    JAGE_CHECK(r.exit_code == 0 && !lines.empty() && j::parse(lines.back(), last, perror) && last.find("ok") != nullptr && last.find("ok")->as_bool());
    JAGE_CHECK(std::any_of(lines.begin(), lines.end(), [](const std::string& l) { return l.find("\"step\":\"export linux") != std::string::npos; }));
    const j::Value* steps = last.find("result") != nullptr ? last.find("result")->find("platforms") : nullptr;
    JAGE_CHECK(steps != nullptr && steps->as_array().size() == 2);
    if (steps != nullptr && steps->as_array().size() == 2) {
        JAGE_CHECK(steps->as_array()[0].find("platform")->as_string() == "linux" && steps->as_array()[0].find("state")->as_string() == "installed");
        JAGE_CHECK(steps->as_array()[1].find("platform")->as_string() == "ios" && steps->as_array()[1].find("state")->as_string() == "failed" && !steps->as_array()[1].find("detail")->as_string().empty());
    }
    JAGE_CHECK(jage::hub::find_engine(jage::hub::installed_engines(home), "cccccccccccc") != nullptr);
    const std::vector<std::vector<std::string>> called = hubtest::calls(c);
    JAGE_CHECK(std::find(called.begin(), called.end(), std::vector<std::string>({"export", "install", "linux", "--progress"})) != called.end());
    // an archive changed after the feed signed it is refused before anything is unpacked: every one of the version, whichever of them the engine takes
    std::vector<p::FileInfo> served;
    std::size_t changed = 0;
    JAGE_CHECK(p::list_directory(feed, served));
    for (const p::FileInfo& f : served) {
        std::vector<std::uint8_t> bytes;
        if (f.directory || f.name.find("eeeeeeeeeeee") == std::string::npos || !p::read_file(p::join(feed, f.name), bytes) || bytes.size() <= 64) continue;
        bytes[bytes.size() / 2] ^= 0x5a;
        JAGE_CHECK(p::write_file(p::join(feed, f.name), bytes));
        ++changed;
    }
    JAGE_CHECK(changed > 0);
    r = hub_home({"engine", "install", "--commit", "eeeeeeeeeeee", "--json"}, state, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text.starts_with("engine install failed: ") && std::count(r.stdout_text.begin(), r.stdout_text.end(), '\n') == 1);
    if (r.stdout_text.find("SHA-256") == std::string::npos) std::printf("    %s", r.stdout_text.c_str());
    JAGE_CHECK(r.stdout_text.find("SHA-256") != std::string::npos);
    JAGE_CHECK(jage::hub::find_engine(jage::hub::installed_engines(home), "eeeeeeeeeeee") == nullptr && !p::exists(p::join(p::join(home, "eeeeeeeeeeee"), "engine")));
}

JAGE_TEST(commands, engine_update_takes_the_newest_sequence_of_the_current_class_and_keeps_engines_projects_record) {
    const jage::test::TempDir tmp("hub-commands-update");
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = tmp.child("w"), scratch = tmp.child("scratch"), feed = tmp.child("feed");
    const std::string recording = hubtest::recorded(hubtest::recorded_numbers().back()), as_b = tmp.child("recording-b");
    JAGE_CHECK(p::create_directories(work) && hubtest::copy_recording(recording, as_b) && hubtest::answer_as(as_b, "bbbbbbbbbbbb"));
    hubtest::Standin a, b;
    std::string archive, error;
    if (!hubtest::pack_standin(home, "aaaaaaaaaaaa", recording, work, scratch, feed, a, archive) || !hubtest::pack_standin(home, "bbbbbbbbbbbb", as_b, work, scratch, feed, b, archive) ||
        !jage::build::add_feed_source(home, jage::build::FeedSource{"local", feed, {}, {}}, error)) {
        std::printf("    %s\n", error.c_str());
        JAGE_CHECK(false);
        return;
    }
    p::ProcessResult r = hub_home({"engine", "update"}, state, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text == "engine update failed: no engine is current: install one and use it, then update\n");
    JAGE_CHECK(hub_home({"engine", "install", "--commit", "aaaaaaaaaaaa", "--use"}, state, home).exit_code == 0);
    // the list names the same version of a later sequence as the update, the offers newest first
    r = hub_home({"engine", "list", "--feeds", "--json"}, state, home);
    j::Value v;
    j::ParseError perror;
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, v, perror) && v.find("update")->type() == j::Type::Object && v.find("update")->find("commit")->as_string() == "bbbbbbbbbbbb");
    const j::Value* offers = v.find("feeds") != nullptr && !v.find("feeds")->as_array().empty() ? v.find("feeds")->as_array()[0].find("engines") : nullptr;
    JAGE_CHECK(offers != nullptr && offers->as_array().size() == 2);
    if (offers != nullptr && offers->as_array().size() == 2) {
        const j::Value& newest = offers->as_array()[0];
        const j::Value& older = offers->as_array()[1];
        JAGE_CHECK(newest.find("commit")->as_string() == "bbbbbbbbbbbb" && newest.find("newer")->as_bool() && !newest.find("installed")->as_bool());
        JAGE_CHECK(older.find("commit")->as_string() == "aaaaaaaaaaaa" && older.find("installed")->as_bool() && !older.find("newer")->as_bool());
        JAGE_CHECK(newest.find("sequence")->as_int() > older.find("sequence")->as_int());
    }
    // a project records the old engine by a prefix: --keep 1 keeps it all the same, and removes the engine no project records
    hubtest::Standin e;
    JAGE_CHECK(hubtest::install_standin(home, "eeeeeeeeeeee", recording, work, scratch, false, e));
    JAGE_CHECK(jage::hub::record_project(state, jage::hub::ProjectEntry{p::join(work, "Game"), "Game", "0.1.0-dev", "aaaaaaa", 1}));
    r = hub_home({"engine", "update", "--keep", "1", "--progress"}, state, home);
    const std::vector<std::string> lines = record_lines(r.stdout_text);
    j::Value last;
    JAGE_CHECK(r.exit_code == 0 && !lines.empty() && j::parse(lines.back(), last, perror) && last.find("ok")->as_bool());
    JAGE_CHECK(std::any_of(lines.begin(), lines.end(), [](const std::string& l) { return l.find("\"step\":\"start check\"") != std::string::npos; }));
    if (const j::Value* res = last.find("result"); res != nullptr) {
        JAGE_CHECK(res->find("updated")->as_bool() && res->find("previous")->as_string() == "aaaaaaaaaaaa" && res->find("engine")->find("commit")->as_string() == "bbbbbbbbbbbb");
        JAGE_CHECK(res->find("feed")->as_string() == "local" && res->find("removed")->as_array().size() == 1 && res->find("removed")->as_array()[0].as_string() == "eeeeeeeeeeee");
        const j::Value* warned = res->find("warnings");
        JAGE_CHECK(warned != nullptr && std::any_of(warned->as_array().begin(), warned->as_array().end(), [](const j::Value& w) { return w.as_string().ends_with("stays: it is kept for a project"); }));
    } else {
        JAGE_CHECK(false);
    }
    const std::vector<jage::hub::InstalledEngineRef> after = jage::hub::installed_engines(home);
    JAGE_CHECK(jage::hub::find_engine(after, "bbbbbbbbbbbb") != nullptr && jage::hub::find_engine(after, "bbbbbbbbbbbb")->current && jage::hub::find_engine(after, "aaaaaaaaaaaa") != nullptr);
    JAGE_CHECK(jage::hub::find_engine(after, "eeeeeeeeeeee") == nullptr);
    // nothing newer: the current engine stays and says so
    r = hub_home({"engine", "update"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && r.stdout_text.starts_with("the current engine 0.1.0-dev bbbbbbbbbbbb ") && r.stdout_text.find("is the newest the feeds offer\n") != std::string::npos);
    JAGE_CHECK(hub_home({"engine", "update", "--keep", "0"}, state, home).exit_code == 2);
}

JAGE_TEST(commands, engine_update_leaves_the_current_engine_when_the_new_one_answers_no_contract) {
    const jage::test::TempDir tmp("hub-commands-update-refused");
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = tmp.child("w"), scratch = tmp.child("scratch"), feed = tmp.child("feed");
    hubtest::Standin a, b;
    std::string archive, error;
    JAGE_CHECK(p::create_directories(work));
    if (!hubtest::pack_standin(home, "aaaaaaaaaaaa", hubtest::recorded(hubtest::recorded_numbers().back()), work, scratch, feed, a, archive) ||
        !hubtest::pack_standin(home, "bbbbbbbbbbbb", hubtest::recorded("before"), work, scratch, feed, b, archive) ||
        !jage::build::add_feed_source(home, jage::build::FeedSource{"local", feed, {}, {}}, error)) {
        std::printf("    %s\n", error.c_str());
        JAGE_CHECK(false);
        return;
    }
    JAGE_CHECK(hub_home({"engine", "install", "--commit", "aaaaaaaaaaaa", "--use"}, state, home).exit_code == 0);
    const p::ProcessResult r = hub_home({"engine", "update"}, state, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text == "engine update failed: engine 0.1.0-dev bbbbbbbbbbbb built before JAGE Hub: 0.1.0-dev aaaaaaaaaaaa stays current\n");
    const std::vector<jage::hub::InstalledEngineRef> after = jage::hub::installed_engines(home);
    JAGE_CHECK(jage::hub::find_engine(after, "aaaaaaaaaaaa") != nullptr && jage::hub::find_engine(after, "aaaaaaaaaaaa")->current && jage::hub::find_engine(after, "bbbbbbbbbbbb") == nullptr);
}

JAGE_TEST(commands, feeds_are_added_by_hand_or_by_access_file_listed_and_removed_and_no_token_is_printed) {
    const jage::test::TempDir tmp("hub-commands-feeds");
    const std::string state = tmp.child("state"), home = tmp.child("home"), folder = tmp.child("F\xC3\xAB" "ed \xC3\x96rdner"), access = tmp.child("studio.jageaccess");
    const std::string secret = "hub-test-token-7f3a9c", work = tmp.child("w"), scratch = tmp.child("scratch");
    hubtest::Standin c;
    std::string archive;
    JAGE_CHECK(p::create_directories(work) && hubtest::pack_standin(home, "cccccccccccc", hubtest::recorded(hubtest::recorded_numbers().back()), work, scratch, folder, c, archive));
    p::ProcessResult r = hub_home({"feed", "list"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && r.stdout_text.starts_with("no feed is configured: "));
    JAGE_CHECK(hub_home({"feed"}, state, home).exit_code == 2 && hub_home({"feed", "add", "only-a-name"}, state, home).exit_code == 2 && hub_home({"feed", "remove"}, state, home).exit_code == 2);
    JAGE_CHECK(hub_home({"feed", "add", "--access", access, "--pin", "00"}, state, home).exit_code == 2);
    // by hand: a folder; plain http to another machine is refused
    r = hub_home({"feed", "add", "local", folder, "--json"}, state, home);
    j::Value v;
    j::ParseError perror;
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, v, perror) && v.find("name")->as_string() == "local" && v.find("location")->as_string().ends_with("\xC3\x96rdner"));
    r = hub_home({"feed", "add", "web", "http://feeds.example.com/jage"}, state, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text.starts_with("feed add failed: ") && std::count(r.stdout_text.begin(), r.stdout_text.end(), '\n') == 1);
    // by access file: the service, its token and the account's name come from the file; the token never reaches an answer or the log
    jage::build::FeedAccess grant{"http://127.0.0.1:9/jage", secret, {}, "studio", p::wall_ns() / 1'000'000'000 + 86400};
    JAGE_CHECK(p::write_text(access, jage::build::write_feed_access(grant)));
    r = hub_home({"feed", "add", "--access", access, "--json"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, v, perror) && v.find("name")->as_string() == "studio" && v.find("location")->as_string() == "http://127.0.0.1:9/jage");
    JAGE_CHECK(v.find("token_file")->as_string().ends_with("feed-access/studio.jageaccess") && r.stdout_text.find(secret) == std::string::npos);
    r = hub_home({"feed", "list"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && r.stdout_text.find("local: ") == 0 && r.stdout_text.find("\nstudio: http://127.0.0.1:9/jage, token file ") != std::string::npos);
    // a service that does not answer is a feed not read, with its reason; the folder beside it is read all the same
    r = hub_home({"engine", "list", "--feeds", "--json"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, v, perror) && v.find("feeds")->as_array().size() == 2 && r.stdout_text.find(secret) == std::string::npos);
    if (v.find("feeds") != nullptr && v.find("feeds")->as_array().size() == 2) {
        const j::Value& local = v.find("feeds")->as_array()[0];
        const j::Value& studio = v.find("feeds")->as_array()[1];
        JAGE_CHECK(local.find("reachable")->as_bool() && local.find("engines")->as_array().size() == 1);
        JAGE_CHECK(!studio.find("reachable")->as_bool() && !studio.find("error")->as_string().empty());
    }
    r = hub_home({"engine", "list", "--feeds"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && r.stdout_text.find("\nfeed studio: http://127.0.0.1:9/jage, not read: ") != std::string::npos && r.stdout_text.find(secret) == std::string::npos);
    // nor a progress record
    r = hub_home({"engine", "list", "--feeds", "--progress"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && r.stdout_text.find("\"step\":\"read feed studio\"") != std::string::npos && r.stdout_text.find(secret) == std::string::npos);
    // an access file that expired, and one used as the token file of another feed: refused by the file's name, never its token
    const std::string expired = tmp.child("expired.jageaccess");
    JAGE_CHECK(p::write_text(expired, jage::build::write_feed_access(jage::build::FeedAccess{"http://127.0.0.1:9/old", secret, {}, "old", 1000})));
    r = hub_home({"feed", "add", "--access", expired}, state, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text.find("expired.jageaccess of old expired on ") != std::string::npos && r.stdout_text.find(secret) == std::string::npos);
    r = hub_home({"feed", "add", "other", "http://127.0.0.1:9/other", "--token-file", access}, state, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text.find("is for the feed http://127.0.0.1:9/jage, not http://127.0.0.1:9/other") != std::string::npos && r.stdout_text.find(secret) == std::string::npos);
    JAGE_CHECK(read_log(state).find(secret) == std::string::npos);
    // a feed's location with an escape sequence (where the system allows it in a name) and a right-to-left override is printed cleaned
#if defined(_WIN32)
    const std::string odd = tmp.child("odd \xE2\x80\xAE" "deef");
#else
    const std::string odd = tmp.child("odd \x1b[31m\xE2\x80\xAE" "deef");
#endif
    JAGE_CHECK(p::create_directories(odd) && hub_home({"feed", "add", "odd", odd}, state, home).exit_code == 0);
    for (const std::vector<std::string_view>& line : {std::vector<std::string_view>{"feed", "list"}, std::vector<std::string_view>{"engine", "list", "--feeds"},
                                                      std::vector<std::string_view>{"engine", "list", "--feeds", "--json"}}) {
        r = hub_home(line, state, home);
        JAGE_CHECK(r.exit_code == 0 && r.stdout_text.find("deef") != std::string::npos && r.stdout_text.find('\x1b') == std::string::npos &&
                   r.stdout_text.find("\\u001b") == std::string::npos && r.stdout_text.find("\xE2\x80\xAE") == std::string::npos);
    }
    JAGE_CHECK(hub_home({"feed", "remove", "odd"}, state, home).exit_code == 0);
    // Bug: the feed went with the chosen file when it was moved or deleted; it is read from the home's copy, this user's alone
    const std::string copy = p::join(home, "feed-access/studio.jageaccess");
    const auto token = [&] {
        std::vector<jage::build::FeedSource> sources;
        std::string value, pin, why;
        if (!jage::build::read_feed_sources(home, sources, why)) return why;
        for (const jage::build::FeedSource& s : sources)
            if (s.name == "studio") return jage::build::read_feed_token(s, p::wall_ns() / 1'000'000'000, value, pin, nullptr, why) ? value : why;
        return std::string("no feed studio");
    };
    JAGE_CHECK(p::remove_file(access) && p::is_owner_only(copy) && p::is_owner_only(p::join(home, "feed-access")) && token() == secret);
    // a newer file for the same feed takes the copy's place; an expired one, and one of another service under the same name, take nothing
    grant.token = "hub-test-token-newer";
    const std::string newer = tmp.child("newer.jageaccess");
    JAGE_CHECK(p::write_text(newer, jage::build::write_feed_access(grant)) && hub_home({"feed", "add", "--access", newer}, state, home).exit_code == 0 && token() == grant.token);
    JAGE_CHECK(p::write_text(newer, jage::build::write_feed_access(jage::build::FeedAccess{grant.feed, secret, {}, "studio", 1000})) && hub_home({"feed", "add", "--access", newer}, state, home).exit_code == 1);
    JAGE_CHECK(p::write_text(newer, jage::build::write_feed_access(jage::build::FeedAccess{"http://127.0.0.1:9/other", secret, {}, "studio", grant.expires})));
    r = hub_home({"feed", "add", "--access", newer}, state, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text.find("a feed named studio is there already") != std::string::npos && token() == grant.token);
    // an account's name never leads out of the folder
    JAGE_CHECK(p::write_text(newer, jage::build::write_feed_access(jage::build::FeedAccess{grant.feed, secret, {}, "../out", grant.expires})) && hub_home({"feed", "add", "--access", newer}, state, home).exit_code == 1);
    JAGE_CHECK(!p::exists(p::join(home, "out.jageaccess")));
    r = hub_home({"feed", "remove", "studio", "--json"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, v, perror) && v.find("removed")->as_string() == "studio" && !p::exists(p::join(home, "feed-access")) && p::exists(newer));
    r = hub_home({"feed", "remove", "studio"}, state, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text.starts_with("feed remove failed: "));
    r = hub_home({"feed", "list", "--json"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, v, perror) && v.find("feeds")->as_array().size() == 1);
    JAGE_CHECK(read_log(state).find(secret) == std::string::npos);
}

namespace {

// The configured location of a feed, as the library writes it into a child's --from.
std::string location_of(const std::string& home, std::string_view name) {
    std::vector<jage::build::FeedSource> sources;
    std::string error;
    if (!jage::build::read_feed_sources(home, sources, error)) return {};
    for (const jage::build::FeedSource& s : sources)
        if (s.name == name) return s.location;
    return {};
}

// `export available --json` of the recording with linux in `state`.
std::string available_with_linux(const std::string& recording, std::string_view state) {
    j::Value v;
    j::ParseError perror;
    if (!j::parse(hubtest::run_stdout(recording, "export.available", 1), v, perror) || v.find("platforms") == nullptr) return {};
    for (j::Value& row : v.find("platforms")->as_array())
        if (row.find("platform")->as_string() == "linux") row.set("state", j::Value(std::string(state)));
    return j::write(v);
}

bool any_word_holds(const std::vector<std::vector<std::string>>& lines, std::string_view text) {
    for (const std::vector<std::string>& line : lines)
        for (const std::string& w : line)
            if (w.find(text) != std::string::npos) return true;
    return false;
}

}  // namespace

JAGE_TEST(commands, export_packages_are_looked_for_in_every_configured_feed_on_install_and_update) {
    const jage::test::TempDir tmp("hub-commands-two-feeds");
    // a home and a state of words with spaces and characters outside ASCII, which the engine program's path carries
    const std::string state = tmp.child("St\xC3\xA4nde mit Raum"), home = tmp.child("H\xC3\xB6me mit Raum"), work = tmp.child("w"), scratch = tmp.child("scratch");
    const std::string nightly = tmp.child("nightly"), vendor = tmp.child("vendor"), recording = tmp.child("recording"), as_b = tmp.child("recording-b");
    JAGE_CHECK(p::create_directories(work) && hubtest::copy_recording(hubtest::recorded(hubtest::recorded_numbers().back()), recording));
    // the engines' own answers: without --from linux comes from whichever feed offers it; --from nightly is refused, nightly offers none
    JAGE_CHECK(hubtest::add_run(recording, "hub-export-any", {"export", "install", "linux", "--progress"}, hubtest::run_stdout(recording, "export.install.progress", 0), 0));
    JAGE_CHECK(hubtest::add_run(recording, "hub-export-nightly", {"export", "install", "linux", "--from", "nightly", "--progress"},
                                "{\"ok\": false, \"error\": \"export install failed: the feed nightly offers no package of linux\", \"seconds\": 0}\n", 1));
    hubtest::Standin a, b, c, f;
    std::string archive, error;
    if (!hubtest::pack_standin(home, "aaaaaaaaaaaa", recording, work, scratch, nightly, a, archive) || !hubtest::pack_standin(home, "cccccccccccc", recording, work, scratch, nightly, c, archive) ||
        !hubtest::pack_standin(home, "ffffffffffff", recording, work, scratch, vendor, f, archive) ||
        !jage::build::add_feed_source(home, jage::build::FeedSource{"nightly", nightly, {}, {}}, error) ||
        !jage::build::add_feed_source(home, jage::build::FeedSource{"vendor", vendor, {}, {}}, error)) {
        std::printf("    %s\n", error.c_str());
        JAGE_CHECK(false);
        return;
    }
    const std::string from_nightly = location_of(home, "nightly"), from_vendor = location_of(home, "vendor");
    JAGE_CHECK(hubtest::copy_recording(recording, as_b) && hubtest::answer_as(as_b, "bbbbbbbbbbbb"));
    JAGE_CHECK(hubtest::add_run(as_b, "upd-available-nightly", {"export", "available", "--from", from_nightly, "--json"}, available_with_linux(recording, "not-offered"), 0));
    JAGE_CHECK(hubtest::add_run(as_b, "upd-available-vendor", {"export", "available", "--from", from_vendor, "--json"}, available_with_linux(recording, "available"), 0));
    const std::string b_linux = p::join(p::join(home, "bbbbbbbbbbbb"), "linux");
    JAGE_CHECK(hubtest::add_run(as_b, "upd-install-vendor", {"export", "install", "linux", "--from", from_vendor, "--json"},
                                j::write(j::Value(j::Object{{"platform", j::Value("linux")}, {"folder", j::Value(b_linux)}})), 0));
    if (!hubtest::pack_standin(home, "bbbbbbbbbbbb", as_b, work, scratch, nightly, b, archive)) {
        JAGE_CHECK(false);
        return;
    }
    JAGE_CHECK(hub_home({"engine", "install", "--commit", "aaaaaaaaaaaa", "--use"}, state, home).exit_code == 0);
    // install: the new engine's export install names no feed, so it finds linux wherever a configured feed offers it
    p::ProcessResult r = hub_home({"engine", "install", "--commit", "cccccccccccc", "--platform", "linux", "--json"}, state, home);
    j::Value v;
    j::ParseError perror;
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, v, perror) && v.find("platforms") != nullptr && v.find("platforms")->as_array().size() == 1);
    if (v.find("platforms") != nullptr && v.find("platforms")->as_array().size() == 1) JAGE_CHECK(v.find("platforms")->as_array()[0].find("state")->as_string() == "installed");
    const std::vector<std::vector<std::string>> c_calls = hubtest::calls(c);
    JAGE_CHECK(std::find(c_calls.begin(), c_calls.end(), std::vector<std::string>({"export", "install", "linux", "--progress"})) != c_calls.end());
    // update: the current engine has linux installed, which only the second feed offers the new engine
    JAGE_CHECK(p::create_directories(p::join(p::join(home, "aaaaaaaaaaaa"), "linux")));
    r = hub_home({"engine", "update", "--keep", "3", "--json"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, v, perror) && v.find("updated") != nullptr && v.find("updated")->as_bool());
    if (r.exit_code != 0) std::printf("    %s\n", r.stdout_text.c_str());
    const j::Value* steps = v.find("platforms");
    JAGE_CHECK(steps != nullptr && steps->as_array().size() == 1);
    if (steps != nullptr && steps->as_array().size() == 1) {
        const j::Value& linux_step = steps->as_array()[0];
        JAGE_CHECK(linux_step.find("platform")->as_string() == "linux" && linux_step.find("state")->as_string() == "installed" && linux_step.find("detail")->as_string() == b_linux);
    }
    JAGE_CHECK(v.find("engine")->find("commit")->as_string() == "bbbbbbbbbbbb" && v.find("feed")->as_string() == "nightly");
    const std::vector<std::vector<std::string>> b_calls = hubtest::calls(b);
    JAGE_CHECK(std::find(b_calls.begin(), b_calls.end(), std::vector<std::string>({"export", "install", "linux", "--from", from_vendor, "--json"})) != b_calls.end());
    JAGE_CHECK(jage::hub::find_engine(jage::hub::installed_engines(home), "bbbbbbbbbbbb")->current);
}

JAGE_TEST(commands, an_engine_before_the_contract_installs_export_packages_through_the_client_and_one_without_the_feature_skips) {
    const jage::test::TempDir tmp("hub-commands-before-export");
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = tmp.child("w"), scratch = tmp.child("scratch"), feed = tmp.child("feed");
    const std::string before = tmp.child("before"), plain = tmp.child("plain");
    JAGE_CHECK(p::create_directories(work) && hubtest::copy_recording(hubtest::recorded("before"), before) && hubtest::copy_recording(hubtest::recorded(hubtest::recorded_numbers().back()), plain));
    // the engine before the contract: its plain line, a warning on stderr, and a refusal of ios
    JAGE_CHECK(hubtest::add_run(before, "hub-export-linux", {"export", "install", "linux"}, "unpacking linux\ninstalled the export package linux\n", 0));
    JAGE_CHECK(hubtest::set_run_member(before, "hub-export-linux", 0, "stderr", j::Value("export: the old engine speaks on stderr\n")));
    JAGE_CHECK(hubtest::add_run(before, "hub-export-ios", {"export", "install", "ios"}, "export install failed: no feed offers ios\n", 1));
    // an engine of the contract whose list lacks export.install.progress
    j::Value contract;
    j::ParseError perror;
    JAGE_CHECK(j::parse(hubtest::run_stdout(plain, "contract", 0), contract, perror) && contract.find("features") != nullptr);
    if (contract.find("features") != nullptr) std::erase_if(contract.find("features")->as_array(), [](const j::Value& f) { return f.as_string() == "export.install.progress"; });
    JAGE_CHECK(hubtest::rewrite_stdout(plain, "contract", j::write(contract), 0));
    hubtest::Standin d, e;
    std::string archive, error;
    if (!hubtest::pack_standin(home, "dddddddddddd", before, work, scratch, feed, d, archive) || !hubtest::pack_standin(home, "eeeeeeeeeeee", plain, work, scratch, feed, e, archive) ||
        !jage::build::add_feed_source(home, jage::build::FeedSource{"local", feed, {}, {}}, error)) {
        std::printf("    %s\n", error.c_str());
        JAGE_CHECK(false);
        return;
    }
    p::ProcessResult r = hub_home({"engine", "install", "--commit", "dddddddddddd", "--platform", "linux", "--platform", "ios", "--json"}, state, home);
    j::Value v;
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, v, perror) && v.find("platforms") != nullptr && v.find("platforms")->as_array().size() == 2);
    if (v.find("platforms") != nullptr && v.find("platforms")->as_array().size() == 2) {
        const j::Value& linux_step = v.find("platforms")->as_array()[0];
        const j::Value& ios_step = v.find("platforms")->as_array()[1];
        JAGE_CHECK(linux_step.find("state")->as_string() == "installed" && linux_step.find("detail")->as_string() == "installed the export package linux");
        JAGE_CHECK(ios_step.find("state")->as_string() == "failed" && ios_step.find("detail")->as_string() == "export install failed: no feed offers ios");
    }
    // its plain line names no feed, runs in the Hub's run folder, and what it wrote on stderr is in hub.log
    const std::vector<std::vector<std::string>> called = hubtest::calls(d);
    JAGE_CHECK(std::find(called.begin(), called.end(), std::vector<std::string>({"export", "install", "linux"})) != called.end());
    JAGE_CHECK(p::resolved_path(hubtest::last_cwd(d)) == p::resolved_path(p::join(state, "run")));
    JAGE_CHECK(read_log(state).find("the old engine speaks on stderr") != std::string::npos);
    // without the feature the platform is skipped with the sentence of its gate
    r = hub_home({"engine", "install", "--commit", "eeeeeeeeeeee", "--platform", "linux", "--json"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, v, perror) && v.find("platforms") != nullptr && v.find("platforms")->as_array().size() == 1);
    if (v.find("platforms") != nullptr && v.find("platforms")->as_array().size() == 1) {
        const j::Value& step = v.find("platforms")->as_array()[0];
        JAGE_CHECK(step.find("state")->as_string() == "skipped" && step.find("detail")->as_string().starts_with("engine 0.1.0-dev eeeeeeeeeeee needs engine "));
    }
}

JAGE_TEST(commands, a_feed_service_over_https_is_read_with_its_pin_and_refused_with_another_pin_or_a_redirect) {
    const jage::test::TempDir tmp("hub-commands-https");
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = tmp.child("w"), scratch = tmp.child("scratch"), served = tmp.child("served");
    const std::string state2 = tmp.child("state2"), home2 = tmp.child("home2"), secret = "hub-https-token-90c1d2";
    const std::int64_t tomorrow = p::wall_ns() / 1'000'000'000 + 86400;
    const bool tls = p::tls_available();
#if defined(__linux__)
    // the engine has no TLS server for Linux: hub.https_source reads from one of Python's
    if (tls) return;
#endif
    if (!tls) {
        // no TLS on this system: the Hub's plain sentence and no token anywhere, and the service on this machine is read over plain http
        const std::string access = tmp.child("studio.jageaccess");
        JAGE_CHECK(p::write_text(access, jage::build::write_feed_access(jage::build::FeedAccess{"https://127.0.0.1:9", secret, {}, "studio", tomorrow})));
        JAGE_CHECK(hub_home({"feed", "add", "--access", access}, state, home).exit_code == 0);
        const p::ProcessResult r = hub_home({"engine", "list", "--feeds", "--json"}, state, home);
        JAGE_CHECK(r.exit_code == 0 && r.stdout_text.find(jage::hub::kNoHttpsSentence) != std::string::npos && r.stdout_text.find(secret) == std::string::npos);
        JAGE_CHECK(hub_home({"feed", "remove", "studio"}, state, home).exit_code == 0);
    }
    hubtest::Standin c;
    std::string archive, error;
    JAGE_CHECK(p::create_directories(work) && hubtest::pack_standin(home, "cccccccccccc", hubtest::recorded(hubtest::recorded_numbers().back()), work, scratch, served, c, archive));
    std::string index, signature, pin;
    JAGE_CHECK(p::read_text(p::join(served, "index.json"), index) && p::read_text(p::join(served, "index.sig"), signature) && p::read_text(p::join(HUB_TLS_FIXTURES, "localhost.sha256"), pin));
    while (!signature.empty() && (signature.back() == '\n' || signature.back() == '\r')) signature.pop_back();
    pin = pin.substr(0, 64);
    // the service: /v1/index of the folder's class, its packages, or a redirect to a plain listener; every request head is kept
    namespace h = jage::assets::http;
    std::mutex mutex;
    std::vector<std::string> seen, seen_plain;
    std::atomic<bool> redirect{false}, stop{false};
    h::Server plain;
    JAGE_CHECK(p::net_init() && plain.listen("127.0.0.1", 0, nullptr, error));
    const std::string elsewhere = "http://127.0.0.1:" + std::to_string(plain.port()) + "/v1/index";
    h::TlsIdentity identity;
    JAGE_CHECK(p::read_file(p::join(HUB_TLS_FIXTURES, "localhost.p12"), identity.pkcs12));
    identity.password = "jage-test";
    // a Windows session without the user's logon credentials (ssh with a key) has no key for a server: checked as the engine's own suites do
    if (tls && !jage::test::tls_keys_storable(identity.pkcs12)) return;
    h::Server service;
    const bool listening = service.listen("127.0.0.1", 0, tls ? &identity : nullptr, error);
    if (!listening) std::printf("    %s\n", error.c_str());
    JAGE_CHECK(listening);
    const std::string url = std::string(tls ? "https" : "http") + "://127.0.0.1:" + std::to_string(service.port());
    h::ServerOptions options;
    options.workers = 2;
    jage::test::Thread plain_thread([&] {
        plain.run([&](const h::Request& req, h::Response& res) {
            const std::lock_guard<std::mutex> hold(mutex);
            seen_plain.push_back(req.path + " " + std::string(req.header("authorization")));
            res.status = 404;
        }, {}, options, [&] { return stop.load(); });
    });
    jage::test::Thread service_thread([&] {
        service.run([&](const h::Request& req, h::Response& res) {
            {
                const std::lock_guard<std::mutex> hold(mutex);
                seen.push_back(req.path + " " + std::string(req.header("authorization")));
            }
            if (redirect.load()) {
                res.status = 302;
                res.headers.push_back(h::Header{"location", elsewhere});
                return;
            }
            if (req.path == "/v1/index") {
                const j::Value view(j::Object{{"format", j::Value("jage-export-feed-view")}, {"version", j::Value(std::int64_t{1})}, {"account", j::Value("studio")},
                                              {"feeds", j::Value(j::Array{j::Value(j::Object{{"class", j::Value("public")}, {"index", j::Value(index)}, {"signature", j::Value(signature)}})})}});
                const std::string body = j::write(view);
                res.status = 200;
                res.body.assign(body.begin(), body.end());
                return;
            }
            std::vector<std::uint8_t> bytes;
            constexpr std::string_view packages = "/v1/packages/public/";
            if (req.path.starts_with(packages) && req.path.find("..") == std::string::npos && p::read_file(p::join(served, req.path.substr(packages.size())), bytes)) {
                res.status = 200;
                res.body = std::move(bytes);
                return;
            }
            res.status = 404;
        }, {}, options, [&] { return stop.load(); });
    });
    const auto heads = [&] {
        const std::lock_guard<std::mutex> hold(mutex);
        return seen;
    };
    // the right pin: the feed reads, and the engine installs from the service with the token sent to it
    const std::string access = tmp.child("studio.jageaccess");
    JAGE_CHECK(p::write_text(access, jage::build::write_feed_access(jage::build::FeedAccess{url, secret, tls ? pin : std::string(), "studio", tomorrow})));
    p::ProcessResult r = hub_home({"feed", "add", "--access", access, "--json"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && r.stdout_text.find(secret) == std::string::npos && p::remove_file(access));  // the home's copy serves from here on
    r = hub_home({"engine", "list", "--feeds", "--json"}, state, home);
    j::Value v;
    j::ParseError perror;
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, v, perror) && v.find("feeds") != nullptr && v.find("feeds")->as_array().size() == 1);
    if (v.find("feeds") != nullptr && v.find("feeds")->as_array().size() == 1) {
        const j::Value& studio = v.find("feeds")->as_array()[0];
        if (!studio.find("reachable")->as_bool()) std::printf("    %s\n", studio.find("error")->as_string().c_str());
        JAGE_CHECK(studio.find("reachable")->as_bool() && studio.find("engines")->as_array().size() == 1);
    }
    r = hub_home({"engine", "install", "--commit", "cccccccccccc", "--feed", "studio", "--progress"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && r.stdout_text.find("\"ok\":true") != std::string::npos && r.stdout_text.find(secret) == std::string::npos);
    JAGE_CHECK(jage::hub::find_engine(jage::hub::installed_engines(home), "cccccccccccc") != nullptr);
    std::vector<std::string> got = heads();
    JAGE_CHECK(!got.empty() && std::all_of(got.begin(), got.end(), [&](const std::string& h) { return h.ends_with(" Bearer " + secret); }));
    JAGE_CHECK(std::any_of(got.begin(), got.end(), [](const std::string& h) { return h.starts_with("/v1/packages/public/"); }));
    if (!tls) {
        stop = true;
        service_thread.join();
        plain_thread.join();
        return;
    }
    // another pin: nothing is read and the service never sees a request, so no token leaves
    const std::string wrong = tmp.child("wrong.jageaccess");
    JAGE_CHECK(p::write_text(wrong, jage::build::write_feed_access(jage::build::FeedAccess{url, secret, std::string(64, '0'), "wrong", tomorrow})));
    JAGE_CHECK(hub_home({"feed", "add", "--access", wrong}, state2, home2).exit_code == 0);
    const std::size_t before_wrong = heads().size();
    r = hub_home({"engine", "list", "--feeds", "--json"}, state2, home2);
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, v, perror) && v.find("feeds") != nullptr && v.find("feeds")->as_array().size() == 1);
    if (v.find("feeds") != nullptr && v.find("feeds")->as_array().size() == 1) {
        const j::Value& f = v.find("feeds")->as_array()[0];
        JAGE_CHECK(!f.find("reachable")->as_bool() && f.find("error")->as_string().find("certificate that does not verify") != std::string::npos);
    }
    JAGE_CHECK(heads().size() == before_wrong);
    // a redirect is a refusal: one request, none to the place it names
    redirect = true;
    const std::size_t before_redirect = heads().size();
    r = hub_home({"engine", "list", "--feeds", "--json"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, v, perror) && v.find("feeds") != nullptr && v.find("feeds")->as_array().size() == 1);
    if (v.find("feeds") != nullptr && v.find("feeds")->as_array().size() == 1) {
        const j::Value& f = v.find("feeds")->as_array()[0];
        JAGE_CHECK(!f.find("reachable")->as_bool() && f.find("error")->as_string().find("answered 302 for /v1/index") != std::string::npos);
    }
    JAGE_CHECK(heads().size() == before_redirect + 1);
    {
        const std::lock_guard<std::mutex> hold(mutex);
        JAGE_CHECK(seen_plain.empty());
    }
    // the token is in no answer, record, log line or argument of the engine's jage
    JAGE_CHECK(r.stdout_text.find(secret) == std::string::npos && read_log(state).find(secret) == std::string::npos && read_log(state2).find(secret) == std::string::npos);
    JAGE_CHECK(!any_word_holds(hubtest::calls(c), secret));
    stop = true;
    service_thread.join();
    plain_thread.join();
}

JAGE_TEST(commands, manual_lists_and_opens_the_chosen_engines_pages_and_refuses_with_the_sentence) {
    const jage::test::TempDir tmp("hub-commands-manual");
    const std::string state = tmp.child("state"), home = tmp.child("home"), work = tmp.child("w"), scratch = tmp.child("scratch");
    p::ProcessResult r = hub_home({"manual", "list"}, state, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text == "no engine is installed: install one first\n");
    JAGE_CHECK(hub_home({"manual", "open", "--chapter", "x"}, state, home).exit_code == 2 && hub_home({"manual", "show"}, state, home).exit_code == 2);
    // A speaks contract 1.11 with the manual; B is an engine of 1.9, before it; C has no pages
    const std::string without_pages = tmp.child("recording-c");
    JAGE_CHECK(p::create_directories(work) && hubtest::copy_recording(hubtest::recorded("1.11"), without_pages));
    const std::string sentence = "this engine has no manual pages (share/jage/docs/manual/html): its Markdown is in share/jage/docs/manual";
    JAGE_CHECK(hubtest::rewrite_stdout(without_pages, "manual", sentence + "\n", 1));
    hubtest::Standin a, b, c;
    if (!hubtest::install_standin(home, "aaaaaaaaaaaa", hubtest::recorded("1.11"), work, scratch, true, a) ||
        !hubtest::install_standin(home, "bbbbbbbbbbbb", hubtest::recorded("1.9"), work, scratch, false, b) ||
        !hubtest::install_standin(home, "cccccccccccc", without_pages, work, scratch, false, c)) {
        JAGE_CHECK(false);
        return;
    }
    // the pages A's manual names: its index and chapter 39 exist, chapter 1 does not
    const std::string html = p::join(a.engine, "share/jage/docs/manual/html");
    JAGE_CHECK(p::create_directories(html) && p::write_text(p::join(html, "index.html"), "<p>index</p>\n") && p::write_text(p::join(html, "39-first-game.html"), "<p>39</p>\n"));
    const std::string index = p::resolved_path(p::join(html, "index.html"));
    // --json is the engine's answer unchanged; the plain text names the engine first
    r = hub_home({"manual", "list", "--json"}, state, home);
    j::Value v;
    j::ParseError perror;
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, v, perror) && v.find("index") != nullptr && v.find("index")->as_string().ends_with("/index.html"));
    JAGE_CHECK(v.find("chapters") != nullptr && v.find("chapters")->as_array().size() > 30 && v.find("index")->as_string().starts_with(a.engine));
    r = hub_home({"manual", "list"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && r.stdout_text.starts_with("engine 0.1.0-dev (aaaaaaaaaaaa)\nindex " + a.engine) && r.stdout_text.find("\n39 ") != std::string::npos);
    // open names the page by its resolved path and, in a batch run, opens nothing
    r = hub_home({"manual", "open", "--chapter", "39", "--json"}, state, home, true);
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, v, perror) && v.find("page")->as_string() == p::resolved_path(p::join(html, "39-first-game.html")) && !v.find("opened")->as_bool());
    r = hub_home({"manual", "open"}, state, home, true);
    JAGE_CHECK(r.exit_code == 0 && r.stdout_text == "the page is " + index + "\n");
    r = hub_home({"manual", "open", "--chapter", "98"}, state, home, true);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text == "the manual of engine 0.1.0-dev (aaaaaaaaaaaa) has no chapter 98\n");
    // a page the list names that is not there is refused before the system's opener sees it
    r = hub_home({"manual", "open", "--chapter", "1"}, state, home, true);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text == "the manual page " + p::join(html, "01-building-and-cli.html") + " is not there\n");
    // an engine before the feature, one without pages and one not installed: the sentence and exit 1
    r = hub_home({"manual", "list", "--engine", "bbbbbbb"}, state, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text == "engine 0.1.0-dev (bbbbbbbbbbbb) " + jage::hub::needs_engine("manual") + "\n");
    r = hub_home({"manual", "open", "--engine", "cccccccccccc"}, state, home, true);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text == sentence + "\n");
    r = hub_home({"manual", "list", "--engine", "1234567"}, state, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text == "no engine of commit 1234567 is installed\n");
    // pages that are no HTML page of the engine, and a manual without an index, are refused with what is wrong
    JAGE_CHECK(p::write_text(p::join(work, "outside.html"), "x") && p::write_text(p::join(html, "tool.exe"), "x"));
    JAGE_CHECK(hubtest::rewrite_stdout(without_pages, "manual",
                                       "{\"index\": \"{work}/outside.html\", \"chapters\": [{\"number\": 1, \"title\": \"T\", \"file\": \"" + p::join(html, "tool.exe") +
                                           "\"}, {\"number\": 2, \"title\": \"T\", \"file\": \"-rf.html\"}]}\n", 0));
    const std::string c_manual = "the manual of engine 0.1.0-dev (cccccccccccc) names ";
    r = hub_home({"manual", "open", "--engine", "cccccccccccc"}, state, home, true);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text.starts_with(c_manual + p::join(work, "outside.html") + ", which lies outside that engine's folder "));
    r = hub_home({"manual", "open", "--engine", "cccccccccccc", "--chapter", "1"}, state, home, true);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text == c_manual + p::join(html, "tool.exe") + ", which is no HTML page by its absolute path\n");
    r = hub_home({"manual", "open", "--engine", "cccccccccccc", "--chapter", "2"}, state, home, true);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text == c_manual + "-rf.html, which is no HTML page by its absolute path\n");
    JAGE_CHECK(hubtest::rewrite_stdout(without_pages, "manual", "{\"index\": \"\", \"chapters\": []}\n", 0));
    r = hub_home({"manual", "open", "--engine", "cccccccccccc"}, state, home, true);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text == "the manual of engine 0.1.0-dev (cccccccccccc) has no index\n");
    // an engine of contract 1.18 names its guides: list shows them, open --guide opens one, an unknown id is refused
    const std::string c_html = p::join(c.engine, "share/jage/docs/manual/html"), guide = p::join(c_html, "guide-01-quickstart.html");
    JAGE_CHECK(p::create_directories(c_html) && p::write_text(guide, "<p>guide</p>\n"));
    JAGE_CHECK(hubtest::rewrite_stdout(without_pages, "manual",
                                       "{\"index\": \"\", \"guides\": [{\"id\": \"01-quickstart\", \"title\": \"Your first 3D game\", \"summary\": \"S.\", \"category\": \"getting-started\", "
                                       "\"level\": \"beginner\", \"minutes\": 10, \"file\": \"" + guide + "\"}], \"chapters\": []}\n", 0));
    r = hub_home({"manual", "list", "--engine", "cccccccccccc"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && r.stdout_text.find("\nguide 01-quickstart Your first 3D game  " + guide + "\n") != std::string::npos);
    r = hub_home({"manual", "open", "--engine", "cccccccccccc", "--guide", "01-quickstart", "--json"}, state, home, true);
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, v, perror) && v.find("page")->as_string() == p::resolved_path(guide));
    r = hub_home({"manual", "open", "--engine", "cccccccccccc", "--guide", "02-none"}, state, home, true);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text == "the manual of engine 0.1.0-dev (cccccccccccc) has no guide 02-none\n");
    JAGE_CHECK(hub_home({"manual", "open", "--guide", "01-quickstart", "--chapter", "3"}, state, home).exit_code == 2);
}

JAGE_TEST(commands, package_passes_to_the_projects_engine_unchanged_and_refuses_what_that_engine_lacks) {
    const jage::test::TempDir tmp("hub-commands-package");
    // a work folder outside ASCII: the arguments reach the engine as they were given on every system
    JAGE_CHECK(p::create_directories(tmp.child("Projekte/\xc3\x9c" "ber Spiel \xe6\x97\xa5\xe6\x9c\xac")));
    const std::string state = tmp.child("state"), home = tmp.child("home"), scratch = tmp.child("scratch");
    const std::string work = p::resolved_path(tmp.child("Projekte/\xc3\x9c" "ber Spiel \xe6\x97\xa5\xe6\x9c\xac")), fixture = p::join(work, "Fixture"), lacking = p::join(work, "Lacking");
    JAGE_CHECK(p::create_directories(fixture) && p::write_text(p::join(fixture, "project.json"), "{}\n"));
    JAGE_CHECK(p::create_directories(lacking) && p::write_text(p::join(lacking, "project.json"), "{}\n"));
    JAGE_CHECK(hub_home({"package"}, state, home).exit_code == 2 && hub_home({"package", "frobnicate"}, state, home).exit_code == 2);
    JAGE_CHECK(hub_home({"package", "cache"}, state, home).exit_code == 2 && hub_home({"package", "list", "--project"}, state, home).exit_code == 2);
    p::ProcessResult r = hub_home({"package", "list", "--project", fixture}, state, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text == "no engine is installed: the Engines page installs one\n");
    // A speaks 1.11; C lists no package feature, as an engine of today's main before the package manager
    const std::string recording = tmp.child("recording-a"), without = tmp.child("recording-c");
    j::Value contract;
    JAGE_CHECK(hubtest::copy_recording(hubtest::recorded("1.11"), recording) && hubtest::copy_recording(recording, without) && hubtest::read_json(p::join(without, "contract.json"), contract));
    // the engine's refusal carries what a terminal would act on, and the engine writes to its stderr
    const std::string bell = "the package store holds no entry \x1b[2Jof tone 1.0.0\x07";
    JAGE_CHECK(hubtest::set_run_member(recording, "package.cache", 2, "stdout", j::Value(bell + "\n")) &&
               hubtest::set_run_member(recording, "package.list", 0, "stderr", j::Value("package: read the lock of the fixture\n")));
    j::Value answer, full;
    j::ParseError perror;
    JAGE_CHECK(j::parse(contract.find("runs")->as_array().front().find("stdout")->as_string(), answer, perror));
    full = answer;
    std::erase_if(answer.find("features")->as_array(), [](const j::Value& f) { return f.as_string().starts_with("package."); });
    JAGE_CHECK(hubtest::rewrite_stdout(without, "contract", j::write(answer), 0));
    // a change's --json answer spans lines; D lists package.info but not package.info.name
    const std::string pretty = "{\n  \"project\": \"{work}/Fixture\",\n  \"lock\": \"written\",\n  \"packages\": [],\n  \"changed\": [{\"name\": \"kit\", \"from\": \"\", \"to\": \"1.4.0\"}],\n  \"notes\": []\n}\n";
    JAGE_CHECK(hubtest::add_run(recording, "hub-add-json", {"package", "add", "../kit", "--project", "{work}/Fixture", "--json"}, pretty, 0));
    const std::string folder_only = tmp.child("recording-d");
    j::Value d_answer = full;
    std::erase_if(d_answer.find("features")->as_array(), [](const j::Value& f) { return f.as_string() == "package.info.name"; });
    JAGE_CHECK(hubtest::copy_recording(recording, folder_only) && hubtest::rewrite_stdout(folder_only, "contract", j::write(d_answer), 0));
    JAGE_CHECK(hubtest::add_run(folder_only, "hub-info-folder", {"package", "info", "./kit", "--project", "{work}/Folder"}, "kit 1.4.0, prefix kit\n", 0));
    hubtest::Standin a, c, d;
    if (!hubtest::install_standin(home, "aaaaaaaaaaaa", recording, work, scratch, true, a) || !hubtest::install_standin(home, "cccccccccccc", without, work, scratch, false, c) ||
        !hubtest::install_standin(home, "dddddddddddd", folder_only, work, scratch, false, d)) {
        JAGE_CHECK(false);
        return;
    }
    // --json is the engine's answer, the same value
    r = hub_home({"package", "list", "--project", fixture, "--json"}, state, home);
    j::Value got;
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, got, perror) && got.find("lock")->as_string() == "current" && got.find("project")->as_string() == fixture);
    JAGE_CHECK(r.stdout_text.find("read the lock") == std::string::npos);
    JAGE_CHECK(hubtest::calls(a).back() == std::vector<std::string>({"package", "list", "--project", fixture, "--json"}));
    // a change streams its records as they come and passes the engine's exit code
    r = hub_home({"package", "add", "../kit", "--project", fixture, "--progress"}, state, home);
    std::vector<std::string> lines;
    for (std::size_t s = 0; s < r.stdout_text.size();) {
        const std::size_t e = std::min(r.stdout_text.find('\n', s), r.stdout_text.size());
        lines.push_back(r.stdout_text.substr(s, e - s));
        s = e + 1;
    }
    JAGE_CHECK(r.exit_code == 0 && lines.size() >= 2 && lines.front().starts_with("{\"progress\":") && j::parse(lines.back(), got, perror) && got.find("ok")->as_bool());
    JAGE_CHECK(hubtest::calls(a).back() == std::vector<std::string>({"package", "add", "../kit", "--project", fixture, "--progress"}));
    r = hub_home({"package", "add", "../no-such-package", "--project", fixture, "--progress"}, state, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text.find("does not exist") != std::string::npos);
    // with --json a change's answer is the engine's one value, written again whole as a query's is
    r = hub_home({"package", "add", "../kit", "--project", fixture, "--json"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, got, perror) && got.find("changed")->as_array().size() == 1 && got.find("project")->as_string() == fixture);
    // info of a folder is package.info: an engine that lists it but not package.info.name passes it, and refuses info by name
    const std::string folder_project = p::join(work, "Folder");
    JAGE_CHECK(p::create_directories(folder_project) && p::write_text(p::join(folder_project, "project.json"), "{}\n"));
    JAGE_CHECK(jage::hub::record_project(state, jage::hub::ProjectEntry{folder_project, "Folder", "0.1.0-dev", "dddddddddddd", 0}));
    r = hub_home({"package", "info", "./kit", "--project", folder_project}, state, home);
    JAGE_CHECK(r.exit_code == 0 && r.stdout_text == "kit 1.4.0, prefix kit\n");
    r = hub_home({"package", "info", "kit", "--project", folder_project}, state, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text == "engine 0.1.0-dev (dddddddddddd) " + jage::hub::needs_engine("package.info.name") + "\n");
    // outside a project the store is the current engine's; the engine's refusal is its sentence, cleaned, and exit 1
    r = hub_home({"package", "cache", "list", "--json"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, got, perror) && got.find("packages")->as_array().size() == 1);
    JAGE_CHECK(hub_home({"package", "cache", "remove", "tone@1.0.0", "--json"}, state, home).exit_code == 0);
    r = hub_home({"package", "cache", "remove", "tone@1.0.0", "--json"}, state, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text.find('\x1b') == std::string::npos && r.stdout_text.find('\x07') == std::string::npos && r.stdout_text.find("of tone 1.0.0") != std::string::npos);
    // the project's own engine decides, and one without the feature is refused before it runs
    JAGE_CHECK(jage::hub::record_project(state, jage::hub::ProjectEntry{lacking, "Lacking", "0.1.0-dev", "cccccccccccc", 0}));
    const std::size_t before = hubtest::calls(c).size();
    r = hub_home({"package", "list", "--project", lacking}, state, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text == "engine 0.1.0-dev (cccccccccccc): packages need " + jage::hub::needs_engine("package.list").substr(6) + "\n");
    const std::vector<std::vector<std::string>> after = hubtest::calls(c);
    JAGE_CHECK(std::none_of(after.begin() + static_cast<std::ptrdiff_t>(std::min(before, after.size())), after.end(), [](const std::vector<std::string>& l) { return !l.empty() && l.front() == "package"; }));
    // an engine's stderr goes to hub.log under its subsystem, never to the terminal
    JAGE_CHECK(read_log(state).find("read the lock of the fixture") != std::string::npos);
}

namespace {

// A recording without the Platforms page's runs of `feature`: the install typed in a terminal without an acceptance gets the recorder's refusal,
// not the page's install of a text accepted before.
bool without_page_runs(const std::string& from, const std::string& to, std::string_view feature) {
    if (!hubtest::copy_recording(from, to)) return false;
    j::Value doc;
    const std::string file = p::join(to, std::string(feature) + ".json");
    if (!hubtest::read_json(file, doc) || doc.find("runs") == nullptr) return false;
    j::Array kept;
    for (const j::Value& run : doc.find("runs")->as_array())
        if (const j::Value* params = run.find("params"); params == nullptr || params->find("page") == nullptr) kept.push_back(run);
    doc.set("runs", j::Value(std::move(kept)));
    return hubtest::write_json(file, doc);
}

}  // namespace

JAGE_TEST(commands, module_device_and_doctor_pass_to_the_chosen_engine_unchanged_and_never_accept_a_licence) {
    const jage::test::TempDir tmp("hub-commands-module");
    // a work folder outside ASCII: the arguments reach the engine as they were given on every system
    JAGE_CHECK(p::create_directories(tmp.child("Projekte/\xc3\x9c" "ber Spiel \xe6\x97\xa5\xe6\x9c\xac")));
    const std::string state = tmp.child("state"), home = tmp.child("home"), scratch = tmp.child("scratch");
    const std::string work = p::resolved_path(tmp.child("Projekte/\xc3\x9c" "ber Spiel \xe6\x97\xa5\xe6\x9c\xac")), fixture = p::join(work, "Fixture");
    JAGE_CHECK(p::create_directories(fixture) && p::write_text(p::join(fixture, "project.json"), "{}\n"));
    JAGE_CHECK(hub_home({"module"}, state, home).exit_code == 2 && hub_home({"module", "frobnicate"}, state, home).exit_code == 2);
    JAGE_CHECK(hub_home({"device"}, state, home).exit_code == 2 && hub_home({"device", "list", "--engine"}, state, home).exit_code == 2);
    p::ProcessResult r = hub_home({"module", "list"}, state, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text == "no engine is installed: install one first\n");
    hubtest::Standin a, b;
    JAGE_CHECK(without_page_runs(hubtest::recorded("1.13"), tmp.child("recording"), "module.install"));
    if (!hubtest::install_standin(home, "aaaaaaaaaaaa", tmp.child("recording"), work, scratch, true, a) ||
        !hubtest::install_standin(home, "bbbbbbbbbbbb", hubtest::recorded("1.11"), work, scratch, false, b)) {
        JAGE_CHECK(false);
        return;
    }
    // --json is the engine's answer, the same value, and the line is the one given
    r = hub_home({"module", "list", "--project", fixture, "--json"}, state, home);
    j::Value got;
    j::ParseError perror;
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, got, perror) && got.find("modules") != nullptr && !got.find("modules")->as_array().empty());
    JAGE_CHECK(hubtest::calls(a).back() == std::vector<std::string>({"engine", "module", "list", "--project", fixture, "--json"}));
    // an install without the person's own --accept-licence is the engine's refusal, the Hub adds nothing to the line
    r = hub_home({"module", "install", "android", "--progress"}, state, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text.find("\"ok\":false") != std::string::npos && r.stdout_text.find("needs the licence fixture-licence") != std::string::npos);
    JAGE_CHECK(hubtest::calls(a).back() == std::vector<std::string>({"engine", "module", "install", "android", "--progress"}));
    // the licence text comes as the engine wrote it, the device list and doctor of the engine --engine names
    r = hub_home({"module", "licence", "android", "--json"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, got, perror) && got.find("licences")->as_array().front().find("text")->as_string().starts_with("Fixture terms \xc2\xa9 2026"));
    // the device list comes from contract 1.20 on, without ANDROID_SERIAL; an engine below speaks to every connected device, so it is not asked
    hubtest::Standin d;
    JAGE_CHECK(hubtest::install_standin(home, "dddddddddddd", hubtest::recorded("1.20"), work, scratch, false, d));
    {
        JAGE_CHECK(p::set_env("ANDROID_SERIAL", "R5CX"));
        r = hub_home({"device", "list", "--platform", "android", "--engine", "ddddddd", "--json"}, state, home);
        (void)p::unset_env("ANDROID_SERIAL");
    }
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, got, perror) && !got.find("devices")->as_array().empty());
    JAGE_CHECK(hubtest::calls(d).back() == std::vector<std::string>({"engine", "devices", "--platform", "android", "--json"}));
    r = hub_home({"device", "list", "--platform", "android", "--engine", "aaaaaaa", "--json"}, state, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text == "engine 0.1.0-dev (aaaaaaaaaaaa) needs an engine of contract 1.20 or newer, which lists devices without speaking to them\n");
    for (const std::vector<std::string>& c : hubtest::calls(a)) JAGE_CHECK(!(c.size() > 1 && c[1] == "devices"));
    r = hub_home({"doctor", "--platform", "linux", "--project", fixture, "--json"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, got, perror) && got.find("findings") != nullptr);
    JAGE_CHECK(hubtest::calls(a).back() == std::vector<std::string>({"doctor", "--platform", "linux", "--project", fixture, "--json"}));
    // a fix installs for minutes: doctor refuses it before the engine runs and names the commands that stream it
    const std::size_t before_fix = hubtest::calls(a).size();
    for (const std::vector<std::string_view>& fix : {std::vector<std::string_view>{"doctor", "--fix", "exports.linux"}, std::vector<std::string_view>{"doctor", "--platform", "android", "--fix=platform.android.tools"}}) {
        r = hub_home(fix, state, home);
        JAGE_CHECK(r.exit_code == 1 && r.stdout_text.starts_with("jage-hub doctor runs no fix: a module's finding with jage-hub module fix <platform> --finding <id>"));
    }
    JAGE_CHECK(hubtest::calls(a).size() == before_fix);
    // B speaks 1.11: no device list, refused before it runs; a commit that names no engine is refused
    r = hub_home({"device", "list", "--engine", "bbbbbbbbbbbb"}, state, home);
    JAGE_CHECK(r.exit_code == 1 && r.stdout_text == "engine 0.1.0-dev (bbbbbbbbbbbb) " + jage::hub::needs_engine("devices") + "\n");
    for (const std::vector<std::string>& c : hubtest::calls(b)) JAGE_CHECK(!(c.size() > 1 && c[1] == "devices"));
    JAGE_CHECK(hub_home({"module", "list", "--engine", "1234567"}, state, home).exit_code == 1);
    // a removal writes the tool home with the fix limit; prune --dry-run is a query
    r = hub_home({"module", "prune", "--dry-run", "--json"}, state, home);
    JAGE_CHECK(r.exit_code == 0 && j::parse(r.stdout_text, got, perror) && got.find("bytes") != nullptr);
}

// The whole way of a Windows release without a publisher: packed by its own switch with a real Hub key, and refused everywhere else.
JAGE_TEST(commands, hub_pack_takes_an_unsigned_windows_folder_by_its_own_switch_and_publish_still_refuses_it) {
    namespace b = jage::build;
    const jage::test::TempDir tmp("hub-commands-unsigned");
    const std::string root = tmp.child("root"), archive = tmp.child("hub.jageexport");
    const b::SigningKey key = hubtest::test_key('1');
    const auto put = [&](std::string_view rel, std::string_view text) {
        const std::string path = p::join(root, rel);
        return p::create_directories(std::string(p::parent_path(path))) && p::write_text(path, text);
    };
    const auto programs = [&] {
        bool ok = true;
        for (const std::string_view exe : {std::string_view("JAGE Hub.exe"), std::string_view("bin/jage-hub.exe"), jage::hub::kWindowsLaunchers[0], jage::hub::kWindowsLaunchers[1], jage::hub::kWindowsHubLauncher})
            ok = put(exe, hubtest::windows_program()) && ok;
        // the program that answers for the folder runs on this system; on Windows it is bin/jage-hub.exe itself
        std::vector<std::uint8_t> exe;
        const std::string program = p::join(root, b::hub_program_name());
        return ok && p::read_file(JAGE_STANDIN_HUB, exe) && p::write_file(program, exe) && p::set_executable(program);
    };
    const auto says = [&](std::string_view system) {
        return put("bin/jage-hub.cfg", "version=1.2.3+c0ffee\ncommit=c0ffee\nsystem=" + std::string(system) + "\nwindow=1\nengine_version=0.1.0\nengine_commit=e1\ntrusts=hub:" + key.public_hex() + ":0\n");
    };
    JAGE_CHECK(programs() && says("windows-x64"));
    const std::string seed(64, '1');
    const auto run = [&](std::vector<std::string_view> args, const std::string& signing_key, const std::string& identity) {
        p::ProcessResult r;
        const std::pair<std::string, std::string> env[] = {{"JAGE_HUB_STATE", tmp.child("state")}, {"JAGE_EXPORT_HOME", tmp.child("home")}, {"JAGE_HUB_TEST_KEYS", key.public_hex()}, {"JAGE_HUB_SIGNING_KEY", signing_key},
                                                           {"JAGE_WINDOWS_SIGN", identity}, {"JAGE_WINDOWS_TIMESTAMP_URL", ""}, {"JAGE_WINDOWS_SIGNER_KEY", ""}, {"JAGE_BATCH", "1"}};
        if (!p::run_process(p::ProgramClass::Engine, HUB_PROGRAM, args, r, {}, env)) std::printf("    cannot start %s\n", HUB_PROGRAM);
        if (r.stdout_text.find(seed) != std::string::npos || r.stderr_text.find(seed) != std::string::npos) std::printf("    the seed is in the output\n");
        JAGE_CHECK(r.stdout_text.find(seed) == std::string::npos && r.stderr_text.find(seed) == std::string::npos);
        return r;
    };
    const std::vector<std::string_view> plain{"hub", "pack", "--root", root, "--out", archive, "--channel", "stable", "--json"};
    std::vector<std::string_view> switched = plain;
    switched.push_back(jage::hub::kWithoutPublisher);
    const auto refused = [&](const p::ProcessResult& r, std::string_view expect) {
        const bool hit = r.exit_code == 3 && r.stdout_text.find(expect) != std::string::npos && !p::exists(archive);
        if (!hit) std::printf("    expected exit 3 naming '%.*s' and no archive, got exit %d: %s\n", static_cast<int>(expect.size()), expect.data(), r.exit_code, r.stdout_text.c_str());
        return hit;
    };
    JAGE_CHECK(refused(run(plain, seed, ""), "a release is packed only from a folder with the vendor's release signature"));
    JAGE_CHECK(refused(run(switched, "", ""), "takes the real Hub key"));
    JAGE_CHECK(refused(run(switched, seed, "thumbprint:" + std::string(40, '0')), "a release whose publisher is named is signed"));
    JAGE_CHECK(put("JAGE Hub.exe", hubtest::windows_program(64)));
    JAGE_CHECK(refused(run(switched, seed, ""), "JAGE Hub.exe carries a signature"));
    JAGE_CHECK(programs() && says("macos-arm64"));
    JAGE_CHECK(refused(run(switched, seed, ""), "this folder's program says it is for macos-arm64"));
    JAGE_CHECK(says("windows-x64"));
    const p::ProcessResult packed = run(switched, seed, "");
    if (packed.exit_code != 0) std::printf("    %s\n", packed.stdout_text.c_str());
    JAGE_CHECK(packed.exit_code == 0 && packed.stdout_text.find("\"development\": false") != std::string::npos && p::exists(archive));
    // the archive carries the Hub key's signature as every other one does, and a feed takes it no more than before
    hubtest::Env trust;
    trust.set("JAGE_HUB_TEST_KEYS", key.public_hex());
    b::HubManifest m;
    std::string signer, error;
    std::vector<std::string> mismatches;
    JAGE_CHECK(b::verify_hub_archive(archive, m, signer, mismatches, error) && mismatches.empty() && signer == b::hub_key_id(key.public_hex()) && m.system == "windows-x64");
    // the release's own form: no key is read, no platform is asked, and only the signing step afterwards puts the archive into a feed
    const std::string bare = tmp.child("bare.jageexport"), feed = tmp.child("sealed"), listed = p::join(feed, "hub/" + b::hub_file_name(m));
    std::vector<std::string_view> without = switched;
    without[5] = bare;
    without.push_back(jage::hub::kWithoutHubKey);
    const p::ProcessResult unsigned_pack = run(without, "", "");
    if (unsigned_pack.exit_code != 0) std::printf("    %s\n", unsigned_pack.stdout_text.c_str());
    JAGE_CHECK(unsigned_pack.exit_code == 0 && unsigned_pack.stdout_text.find("\"key\": \"\"") != std::string::npos && p::exists(bare));
    JAGE_CHECK(!b::verify_hub_archive(bare, m, signer, mismatches, error) && error.find("carries no JAGE Hub signature") != std::string::npos);
    without.erase(without.end() - 2);
    without[5] = archive;
    JAGE_CHECK(p::remove_file(archive) && refused(run(without, "", ""), "a release is packed only from a folder with the vendor's release signature"));
    const p::ProcessResult unlisted = run({"hub", "publish", bare, "--feed", tmp.child("feed"), "--json"}, seed, "");
    JAGE_CHECK(unlisted.exit_code == 3 && unlisted.stdout_text.find("carries no JAGE Hub signature") != std::string::npos && !p::exists(tmp.child("feed/hub/hub.json")));
    // sealed: the same archive but for the signature, listed; without the key, a second time or changed it is refused
    JAGE_CHECK(run({"hub", "seal", bare, "--feed", feed, "--json"}, std::string(64, '2'), "").exit_code == 1 && !p::exists(p::join(feed, "hub/hub.json")));
    const p::ProcessResult sealed = run({"hub", "seal", bare, "--feed", feed, "--json"}, seed, "");
    if (sealed.exit_code != 0) std::printf("    %s\n", sealed.stdout_text.c_str());
    JAGE_CHECK(sealed.exit_code == 0 && p::exists(p::join(feed, "hub/hub.json")) && p::exists(p::join(feed, "hub/hub.sig")));
    b::HubManifest after;
    JAGE_CHECK(b::verify_hub_archive(listed, after, signer, mismatches, error) && mismatches.empty() && signer == b::hub_key_id(key.public_hex()));
    std::vector<std::uint8_t> one, two;
    b::ZipTree plain_tree, sealed_tree;
    JAGE_CHECK(plain_tree.open(bare, "", error) && sealed_tree.open(listed, "", error) && plain_tree.read(b::kArchiveNames.manifest, one) && sealed_tree.read(b::kArchiveNames.manifest, two) && one == two);
    JAGE_CHECK(run({"hub", "seal", listed, "--feed", feed, "--json"}, seed, "").stdout_text.find("carries the signature of the Hub key") != std::string::npos);
    std::vector<std::uint8_t> bytes;
    JAGE_CHECK(p::read_file(bare, bytes));
    bytes[bytes.size() / 2] ^= 1;
    JAGE_CHECK(p::write_file(bare, bytes) && run({"hub", "seal", bare, "--feed", feed, "--json"}, seed, "").exit_code == 1);
    JAGE_CHECK(p::write_file(archive, two));
    const p::ProcessResult published = run({"hub", "publish", archive, "--feed", tmp.child("feed"), "--json"}, seed, "");
    JAGE_CHECK(published.exit_code == 3 && !p::exists(tmp.child("feed/hub/hub.json")));
    if (published.exit_code != 3) std::printf("    publish: %s\n", published.stdout_text.c_str());
}
