#include "process_identity.hpp"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#elif defined(__APPLE__)
#include <libproc.h>
#include <sys/sysctl.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <cstddef>
#include <vector>

namespace jage::hub {

#if defined(_WIN32)
namespace {

struct Process {
    HANDLE h;
    explicit Process(std::uint32_t pid) : h(pid != 0 ? ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr) {}
    ~Process() { if (h != nullptr) ::CloseHandle(h); }
    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;
};

}  // namespace

std::string process_started(std::uint32_t pid) {
    const Process p(pid);
    FILETIME created{}, ended{}, kernel{}, user{};
    if (p.h == nullptr || !::GetProcessTimes(p.h, &created, &ended, &kernel, &user)) return {};
    return std::to_string((static_cast<std::uint64_t>(created.dwHighDateTime) << 32) | created.dwLowDateTime);
}

std::string process_program(std::uint32_t pid) {
    const Process p(pid);
    std::vector<wchar_t> wide(32768);
    DWORD n = static_cast<DWORD>(wide.size());
    if (p.h == nullptr || !::QueryFullProcessImageNameW(p.h, 0, wide.data(), &n) || n == 0) return {};
    const int bytes = ::WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(n), nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) return {};
    std::string out(static_cast<std::size_t>(bytes), '\0');
    (void)::WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(n), out.data(), bytes, nullptr, nullptr);
    std::replace(out.begin(), out.end(), '\\', '/');
    return out;
}
#elif defined(__APPLE__)
std::string process_started(std::uint32_t pid) {
    if (pid == 0 || pid > 0x7fffffffu) return {};
    int name[] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, static_cast<int>(pid)};
    kinfo_proc info{};
    std::size_t size = sizeof info;
    if (::sysctl(name, 4, &info, &size, nullptr, 0) != 0 || size == 0) return {};
    const timeval& t = info.kp_proc.p_starttime;
    return std::to_string(static_cast<std::int64_t>(t.tv_sec) * 1'000'000 + t.tv_usec);
}

std::string process_program(std::uint32_t pid) {
    if (pid == 0 || pid > 0x7fffffffu) return {};
    char path[PROC_PIDPATHINFO_MAXSIZE];
    const int n = ::proc_pidpath(static_cast<int>(pid), path, sizeof path);
    return n > 0 ? std::string(path, static_cast<std::size_t>(n)) : std::string();
}
#else
namespace {

// a file of /proc says it has no bytes, so platform::read_text reads none
std::string proc_text(const std::string& path) {
    char bytes[2048];
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return {};
    const ssize_t n = ::read(fd, bytes, sizeof bytes);
    (void)::close(fd);
    return n > 0 ? std::string(bytes, static_cast<std::size_t>(n)) : std::string();
}

}  // namespace

std::string process_started(std::uint32_t pid) {
    if (pid == 0) return {};
    const std::string stat = proc_text("/proc/" + std::to_string(pid) + "/stat"), boot = proc_text("/proc/sys/kernel/random/boot_id");
    // field 22, counted after the program's name, which may hold spaces and brackets
    std::size_t at = stat.rfind(')');
    for (int field = 2; field < 22 && at != std::string::npos; ++field) at = stat.find(' ', at + 1);
    if (at == std::string::npos) return {};
    const std::string ticks = stat.substr(at + 1, stat.find(' ', at + 1) - at - 1);
    // the ticks count from the boot
    return ticks + "@" + boot.substr(0, boot.find('\n'));
}

std::string process_program(std::uint32_t pid) {
    std::vector<char> path(4096);
    const ssize_t n = pid != 0 ? ::readlink(("/proc/" + std::to_string(pid) + "/exe").c_str(), path.data(), path.size()) : -1;
    return n > 0 ? std::string(path.data(), static_cast<std::size_t>(n)) : std::string();
}
#endif

}  // namespace jage::hub
