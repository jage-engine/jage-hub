// Stand-in for JAGE Hub's console program: hub status --json from the .cfg beside it, each call logged to JAGE_STANDIN_HUB_LOG;
// hub install, remove and trusted call the package library as the Hub does; running-engine and running-hub print those checks.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

#include "jage/platform/entry.hpp"
#include "jage/build/export_package.hpp"
#include "jage/build/hub_package.hpp"
#include "jage/platform/file.hpp"
#include "jage/platform/process.hpp"

namespace p = jage::platform;

int main(int argc, char** argv) {
    const jage::platform::EntryArguments entry_arguments(argc, argv);
    std::map<std::string, std::string> cfg;
    std::string text;
    std::string exe = p::executable_path();
    if (exe.ends_with(".exe")) exe.resize(exe.size() - 4);
    if (p::read_text(exe + ".cfg", text)) {
        std::size_t start = 0;
        while (start < text.size()) {
            const std::size_t end = std::min(text.find('\n', start), text.size());
            std::string line = text.substr(start, end - start);
            if (line.ends_with('\r')) line.pop_back();
            if (const std::size_t eq = line.find('='); eq != std::string::npos) cfg[line.substr(0, eq)] = line.substr(eq + 1);
            start = end + 1;
        }
    }
    const std::vector<std::string> args(argv + 1, argv + argc);
    std::string log_file;
    if (p::get_env("JAGE_STANDIN_HUB_LOG", log_file) && !log_file.empty()) {
        std::string line;
        for (const std::string& a : args) line += (line.empty() ? "" : "\t") + a;
        p::AppendFile log;
        if (log.open(log_file)) (void)log.write(line + "\n");
    }
    if (const auto it = cfg.find("dump_env"); it != cfg.end() && !it->second.empty()) {
        std::string names;
        for (const std::string& n : p::environment_names()) names += n + "\n";
        (void)p::write_text(it->second, names);
    }
    const auto arg = [&](std::size_t i) { return i < args.size() ? args[i] : std::string(); };
    if (arg(0) == "args") {
        const std::vector<std::string> all = p::process_arguments();
        for (std::size_t i = 1; i < all.size(); ++i) std::printf("[%s]", all[i].c_str());
        std::printf("\n");
        std::fprintf(stderr, "[stderr %s]\n", arg(1).c_str());
        return std::atoi(arg(1).c_str());
    }
    if (arg(0) == "hub" && arg(1) == "status") {
        // trusts=<kind>:<key>:<0|1>,...
        std::string trusts, list = cfg["trusts"];
        while (!list.empty()) {
            const std::size_t comma = list.find(',');
            const std::string item = list.substr(0, comma);
            list = comma == std::string::npos ? std::string() : list.substr(comma + 1);
            const std::size_t a = item.find(':'), b = item.rfind(':');
            if (a == std::string::npos || b == a) continue;
            trusts += std::string(trusts.empty() ? "" : ", ") + "{\"kind\": \"" + item.substr(0, a) + "\", \"key\": \"" + item.substr(a + 1, b - a - 1) + "\", \"development\": " +
                      (item.substr(b + 1) == "1" ? "true" : "false") + "}";
        }
        std::printf("{\"version\": \"%s\", \"commit\": \"%s\", \"system\": \"%s\", \"window\": %s, \"engine\": {\"version\": \"%s\", \"commit\": \"%s\"}, "
                    "\"contract\": {\"min\": 1, \"max\": 1}, \"trusts\": [%s]}\n",
                    cfg["version"].c_str(), cfg["commit"].c_str(), cfg["system"].c_str(), cfg["window"] == "0" ? "false" : "true", cfg["engine_version"].c_str(),
                    cfg["engine_commit"].c_str(), trusts.c_str());
        return 0;
    }
    if (arg(0) == "hub" && arg(1) == "trusted") {
        for (const jage::build::HubKey& k : jage::build::trusted_hub_keys()) std::printf("%s%s\n", k.public_key.c_str(), k.development ? " development" : "");
        return 0;
    }
    if (arg(0) == "hub" && arg(1) == "team") {
        std::printf("%s\n", jage::build::hub_vendor_team().c_str());
        return 0;
    }
    if (arg(0) == "build-tree") {
        std::printf("%d\n", jage::build::engine_in_build_tree() ? 1 : 0);
        return 0;
    }
    if (arg(0) == "verify") {
        jage::build::InstalledHub x;
        jage::build::HubVerifyCount count;
        std::vector<std::string> mismatches;
        std::string error;
        const bool ok = jage::build::verify_hub(arg(1), arg(2), false, x, mismatches, count, error);
        std::printf("ok=%d files=%zu hashed=%zu skipped=%zu mismatches=%zu error=%s\n", ok ? 1 : 0, count.files, count.hashed, count.skipped, mismatches.size(), error.c_str());
        for (const std::string& m : mismatches) std::printf("mismatch %s\n", m.c_str());
        return ok ? 0 : 1;
    }
    if (arg(0) == "hub" && arg(1) == "remove") {
        bool was_current = false;
        std::string error;
        if (!jage::build::remove_hub({}, arg(2), was_current, error)) { std::printf("%s\n", error.c_str()); return 1; }
        std::printf("removed %s\n", arg(2).c_str());
        return 0;
    }
    if (arg(0) == "hub" && arg(1) == "install" && arg(2) == "--from") {
        jage::build::HubInstallOptions o;
        o.from = arg(3);
        jage::build::InstalledHub x;
        std::string error;
        if (!jage::build::install_hub(o, x, error)) { std::printf("%s\n", error.c_str()); return 1; }
        std::printf("installed %s\n", x.manifest.hub_version.c_str());
        return 0;
    }
    if (arg(0) == "running-engine") {
        jage::build::InstalledEngine x;
        std::vector<std::string> mismatches;
        bool packaged = true;
        std::string error;
        const bool ok = jage::build::verify_running_engine(x, mismatches, packaged, error);
        std::printf("ok=%d packaged=%d error=%s\n", ok ? 1 : 0, packaged ? 1 : 0, error.c_str());
        return ok ? 0 : 1;
    }
    if (arg(0) == "running-hub") {
        jage::build::InstalledHub x;
        jage::build::HubVerifyCount count;
        std::vector<std::string> mismatches;
        bool packaged = true;
        std::string error;
        const bool ok = jage::build::check_running_hub(x, mismatches, packaged, count, error);
        std::printf("ok=%d packaged=%d files=%zu hashed=%zu skipped=%zu mismatches=%zu folder=%s error=%s\n", ok ? 1 : 0, packaged ? 1 : 0, count.files, count.hashed, count.skipped,
                    mismatches.size(), x.folder.c_str(), error.c_str());
        for (const std::string& m : mismatches) std::printf("mismatch %s\n", m.c_str());
        return ok ? 0 : 1;
    }
    if (arg(0) == "fail") {
        std::fprintf(stderr, "the stand-in refuses\n");
        std::printf("refused by the stand-in\n");
        return 3;
    }
    std::printf("stand-in hub:");
    for (const std::string& a : args) std::printf(" %s", a.c_str());
    std::printf("\n");
    return 0;
}
