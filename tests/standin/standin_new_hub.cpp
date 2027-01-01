// jage_standin_new_hub: a new JAGE Hub that never confirms its update; its .cfg says whether it ends at once or stays silent.
#include <string>

#include "jage/platform/file.hpp"
#include "jage/platform/process.hpp"
#include "jage/platform/time.hpp"

namespace p = jage::platform;

int main() {
    std::string exe = p::executable_path(), cfg, state;
    if (exe.ends_with(".exe")) exe.resize(exe.size() - 4);
    (void)p::read_text(exe + ".cfg", cfg);
    const bool has_state = p::get_env("JAGE_HUB_STATE", state) && !state.empty();
    if (cfg.starts_with("silent")) {
        // a window that hangs before its first paint: it holds the instance lock as a new window Hub does from its start
        p::FileLock instance;
        if (has_state) (void)instance.acquire(p::join(state, "instance.lock"));
        for (int i = 0; i < 1200; ++i) p::sleep_ns(50'000'000);
        return 0;
    }
    if (has_state) {
        p::AppendFile log;
        if (p::create_directories(p::join(state, "logs")) && log.open(p::join(p::join(state, "logs"), "hub.log"))) (void)log.write("standin error hub: the new JAGE Hub cannot start\n");
    }
    return 3;
}
