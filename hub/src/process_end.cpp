#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <signal.h>
#include <unistd.h>
#endif

#include "self_update.hpp"

namespace jage::hub {

void end_process(std::uint32_t pid) noexcept {
    if (pid == 0) return;
#if defined(_WIN32)
    HANDLE h = ::OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid);
    if (h == nullptr) return;
    (void)::TerminateProcess(h, 1);
    (void)::WaitForSingleObject(h, 5000);
    ::CloseHandle(h);
#else
    if (pid > 0x7fffffffu) return;
    const pid_t p = static_cast<pid_t>(pid);
    // a detached start runs in a session of its own: its group goes with it, and never this process's group
    const pid_t group = ::getpgid(p);
    if (group > 1 && group != ::getpgrp()) (void)::kill(-group, SIGKILL);
    (void)::kill(p, SIGKILL);
#endif
}

}  // namespace jage::hub
