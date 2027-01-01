// Start the selected Hub with this launcher's name and arguments.
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "jage/build/hub_selection.hpp"
#include "hub_names.hpp"
#include "jage/core/diagnostics.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
#if defined(__linux__) && defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define JAGE_LAUNCHER_TSAN 1
#include <sys/personality.h>
#endif
#endif
#if defined(__linux__) && !defined(JAGE_LAUNCHER_TSAN) && defined(__SANITIZE_THREAD__)
#define JAGE_LAUNCHER_TSAN 1
#include <sys/personality.h>
#endif
#endif

namespace {

namespace b = jage::build;
namespace c = jage::core;

// a launcher refusal: no engine started
constexpr int kRefused = 2;

constexpr std::string_view kPrefix = "JAGE Hub: ";
constexpr std::string_view kSelectOne = "jage-hub-package use <version> selects one";
constexpr std::size_t kSelectionLimit = b::kHubSelectionLimit;

enum class Read { Ok, Missing, Refused };

#if defined(_WIN32)

using Path = std::wstring;
constexpr wchar_t kSlash = L'\\';
constexpr std::wstring_view kSeparators = L"\\/";
[[maybe_unused]] constexpr std::wstring_view kProgram = L"jage.exe";
[[maybe_unused]] constexpr std::wstring_view kSuffix = L".exe";

std::string narrow(const Path& w) {
    const int n = ::WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<std::size_t>(n > 0 ? n : 0), '\0');
    if (n > 0) (void)::WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

Path widen(std::string_view s) {
    const int n = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    Path w(static_cast<std::size_t>(n > 0 ? n : 0), L'\0');
    if (n > 0) (void)::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

// the one line on the error stream: UTF-16 to a console, so a home of any name reads in any code page; UTF-8 bytes to a pipe or file
void sink(const c::Diagnostic& d, void*) {
    if (d.severity < c::Severity::Warning) return;
    const std::string line = std::string(kPrefix) + std::string(d.message) + "\n";
    const HANDLE err = ::GetStdHandle(STD_ERROR_HANDLE);
    DWORD mode = 0, written = 0;
    if (err != nullptr && err != INVALID_HANDLE_VALUE && ::GetConsoleMode(err, &mode) != 0) {
        const Path w = widen(line);
        (void)::WriteConsoleW(err, w.data(), static_cast<DWORD>(w.size()), &written, nullptr);
        return;
    }
    // the window launcher started from the Start menu has no stream to write to: the person reads the line in a box
    if (err == nullptr || err == INVALID_HANDLE_VALUE) {
        (void)::MessageBoxW(nullptr, widen(d.message).c_str(), L"JAGE Hub", MB_OK | MB_ICONERROR);
        return;
    }
    std::fwrite(line.data(), 1, line.size(), stderr);
    std::fflush(stderr);
}

Path self_path() {
    Path buf(512, L'\0');
    for (;;) {
        const DWORD n = ::GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (n == 0) return {};
        if (n < buf.size()) { buf.resize(n); return buf; }
        if (buf.size() >= 32768) return {};
        buf.resize(buf.size() * 2);
    }
}

// a path for the file calls with the extended-length prefix, so no length limit applies
Path long_path(const Path& p) {
    if (p.starts_with(L"\\\\?\\") || p.starts_with(L"\\\\.\\")) return p;
    if (p.starts_with(L"\\\\")) return L"\\\\?\\UNC\\" + p.substr(2);
    return L"\\\\?\\" + p;
}

// The open handles of the walk: each folder and the program held without delete sharing, so none is renamed or replaced until the engine runs.
struct Walk {
    std::vector<HANDLE> held;
    std::string open_name;  // on macOS only: a folder others may write to
    Walk() = default;
    Walk(const Walk&) = delete;
    Walk& operator=(const Walk&) = delete;
    ~Walk() { release(); }
    void release() noexcept {
        for (const HANDLE h : held) ::CloseHandle(h);
        held.clear();
    }
    // the folder or file at `p` itself, no reparse point; `follow` for the home, which may lie below a link of the user's
    bool open(const Path& p, bool folder, bool follow = false) {
        const DWORD access = folder ? static_cast<DWORD>(FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES) : static_cast<DWORD>(GENERIC_READ);
        const DWORD flags = (folder ? static_cast<DWORD>(FILE_FLAG_BACKUP_SEMANTICS) : 0u) | (follow ? 0u : static_cast<DWORD>(FILE_FLAG_OPEN_REPARSE_POINT));
        const DWORD share = folder ? static_cast<DWORD>(FILE_SHARE_READ | FILE_SHARE_WRITE) : static_cast<DWORD>(FILE_SHARE_READ);
        const HANDLE h = ::CreateFileW(long_path(p).c_str(), access, share, nullptr, OPEN_EXISTING, flags, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        held.push_back(h);
        BY_HANDLE_FILE_INFORMATION info{};
        return ::GetFileInformationByHandle(h, &info) != 0 && (follow || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0) &&
               ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) == folder;
    }
};

// `selected`, opened once without following a link and checked on that handle: a regular file of one name, read from the handle
Read read_selection(const Walk&, const Path& file, std::string& text) {
    const Path name = long_path(file);
    HANDLE h = ::CreateFileW(name.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    // a use that replaced it the MoveFileExW way, or another program's writer: a few short waits
    for (int attempt = 0; h == INVALID_HANDLE_VALUE && attempt < 20 && (::GetLastError() == ERROR_SHARING_VIOLATION || ::GetLastError() == ERROR_ACCESS_DENIED); ++attempt) {
        ::Sleep(1);
        h = ::CreateFileW(name.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    }
    if (h == INVALID_HANDLE_VALUE) return ::GetLastError() == ERROR_FILE_NOT_FOUND ? Read::Missing : Read::Refused;
    BY_HANDLE_FILE_INFORMATION info{};
    char buf[kSelectionLimit + 1];
    DWORD got = 0;
    const bool ok = ::GetFileInformationByHandle(h, &info) != 0 && (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) == 0 && info.nNumberOfLinks <= 1 &&
                    ::ReadFile(h, buf, static_cast<DWORD>(sizeof buf), &got, nullptr) != 0 && got <= kSelectionLimit;
    ::CloseHandle(h);
    if (!ok) return Read::Refused;
    text.assign(buf, got);
    return Read::Ok;
}


int start(const Path& program, Walk& walk, int, char**) {
    // the command line as it came, the program's own name replaced: every argument reaches the engine byte for byte
    const wchar_t* rest = ::GetCommandLineW();
    if (*rest == L'"') {
        ++rest;
        while (*rest != L'\0' && *rest != L'"') ++rest;
        if (*rest == L'"') ++rest;
    } else {
        while (*rest != L'\0' && *rest != L' ' && *rest != L'\t') ++rest;
    }
    Path line = L"\"" + program + L"\"" + rest;
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = ::GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = ::GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = ::GetStdHandle(STD_ERROR_HANDLE);
    for (const HANDLE h : {si.hStdInput, si.hStdOutput, si.hStdError})
        if (h != nullptr && h != INVALID_HANDLE_VALUE) (void)::SetHandleInformation(h, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    // the shell's start state (minimised, the shortcut's taskbar identity) goes on to the window
    STARTUPINFOW shell{};
    shell.cb = sizeof shell;
    ::GetStartupInfoW(&shell);
    si.dwFlags |= shell.dwFlags & (STARTF_USESHOWWINDOW | STARTF_TITLEISLINKNAME | STARTF_TITLEISAPPID);
    si.wShowWindow = shell.wShowWindow;
    si.lpTitle = shell.lpTitle;
    // the Hub is a window of its own: started, and the launcher ends, so uninstall can delete it
    PROCESS_INFORMATION hub{};
    if (!::CreateProcessW(long_path(program).c_str(), line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &hub)) {
        const DWORD error = ::GetLastError();
        c::emit(c::Severity::Error, "launcher", "cannot start " + narrow(program) + ": Windows error " + std::to_string(error) + "; jage-hub-package use <version> selects another JAGE Hub");
        return kRefused;
    }
    walk.release();
    ::CloseHandle(hub.hThread);
    ::CloseHandle(hub.hProcess);
    return 0;
}

#else

using Path = std::string;
constexpr char kSlash = '/';
constexpr std::string_view kSeparators = "/";
[[maybe_unused]] constexpr std::string_view kProgram = "jage";
[[maybe_unused]] constexpr std::string_view kSuffix = "";

const std::string& narrow(const Path& p) { return p; }
Path widen(std::string_view s) { return Path(s); }

void sink(const c::Diagnostic& d, void*) {
    if (d.severity < c::Severity::Warning) return;
    std::fprintf(stderr, "%.*s%.*s\n", static_cast<int>(kPrefix.size()), kPrefix.data(), static_cast<int>(d.message.size()), d.message.data());
}

Path self_path() {
#if defined(__APPLE__)
    std::uint32_t size = 0;
    (void)_NSGetExecutablePath(nullptr, &size);
    std::string buf(size, '\0');
    if (_NSGetExecutablePath(buf.data(), &size) != 0) return {};
    buf.resize(std::strlen(buf.c_str()));
#else
    std::string buf(PATH_MAX, '\0');
    const ssize_t n = ::readlink("/proc/self/exe", buf.data(), buf.size());
    if (n <= 0 || static_cast<std::size_t>(n) >= buf.size()) return {};
    buf.resize(static_cast<std::size_t>(n));
#endif
    // a link to the launcher (a ~/.local/bin entry) is followed to the launcher itself
    char* real = ::realpath(buf.c_str(), nullptr);
    if (real == nullptr) return {};
    std::string out(real);
    std::free(real);
    return out;
}

// The folders of the walk, each opened below the one before without following a link and checked on its descriptor.
struct Walk {
    int fd = -1;
    std::string open_name;  // on macOS: the folder others may write to, refused
    Walk() = default;
    Walk(const Walk&) = delete;
    Walk& operator=(const Walk&) = delete;
    ~Walk() { release(); }
    void release() noexcept {
        if (fd >= 0) ::close(fd);
        fd = -1;
    }
    // the home itself, which may lie below a link of the user's; then a folder of the walk by its name
    bool open(const Path& p, bool folder, bool follow = false) {
        const int next = follow ? ::open(p.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC) : ::openat(fd, std::string(name_of(p)).c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | (folder ? O_DIRECTORY : O_NONBLOCK));
        release();
        if (next < 0) return false;
        fd = next;
        struct ::stat st {};
        if (::fstat(fd, &st) != 0 || (folder ? !S_ISDIR(st.st_mode) : !S_ISREG(st.st_mode))) return false;
#if defined(__APPLE__)
        // macOS has no fexecve: the engine is started by its path, so no folder on it may be written by anyone but this user
        if (folder && (st.st_uid != ::geteuid() || (st.st_mode & (S_IWGRP | S_IWOTH)) != 0)) { open_name = p; return false; }
#endif
        return true;
    }
    static std::string_view name_of(const Path& p) {
        const std::size_t at = p.find_last_of('/');
        return at == Path::npos ? std::string_view(p) : std::string_view(p).substr(at + 1);
    }
};

// `selected`, opened once below the open current folder without following a link and checked on that descriptor: a regular file of one name, read from it
Read read_selection(const Walk& walk, const Path&, std::string& text) {
    const int fd = ::openat(walk.fd, std::string(b::kHubSelection).c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return errno == ENOENT ? Read::Missing : Read::Refused;
    struct ::stat st {};
    char buf[kSelectionLimit + 1];
    ssize_t got = -1;
    if (::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_nlink <= 1)
        do got = ::read(fd, buf, sizeof buf);
        while (got < 0 && errno == EINTR);
    ::close(fd);
    if (got < 0 || static_cast<std::size_t>(got) > kSelectionLimit) return Read::Refused;
    text.assign(buf, static_cast<std::size_t>(got));
    return Read::Ok;
}

int start(const Path& program, Walk& walk, int, char** argv) {
    // the caller's argv[0] stays; Linux starts the very file the walk checked, macOS the path the walk checked
#if defined(__linux__)
#if defined(JAGE_LAUNCHER_TSAN)
    // TSan re-executes an incompatible layout by AT_EXECFN, which for fexecve names the closed descriptor: start it fixed
    if (const int persona = ::personality(0xffffffff); persona != -1) (void)::personality(static_cast<unsigned long>(persona) | static_cast<unsigned long>(ADDR_NO_RANDOMIZE));
#endif
    ::fexecve(walk.fd, argv, ::environ);
#else
    ::execv(program.c_str(), argv);
#endif
    const int error = errno;
    walk.release();
    c::emit(c::Severity::Error, "launcher", "cannot start " + program + ": " + std::strerror(error) + "; jage-hub-package use <version> selects another JAGE Hub");
    return kRefused;
}

#endif

Path parent(const Path& p) {
    const std::size_t at = p.find_last_of(kSeparators);
    return at == Path::npos ? Path() : p.substr(0, at);
}

Path name_of(const Path& p) {
    const std::size_t at = p.find_last_of(kSeparators);
    return at == Path::npos ? p : p.substr(at + 1);
}

Path joined(const Path& a, const Path& b) { return a + kSlash + b; }

// a folder's name as the launcher's path spells it, without case on Windows
bool named(const Path& p, std::string_view name) {
    const Path n = name_of(p);
    if (n.size() != name.size()) return false;
    for (std::size_t i = 0; i < n.size(); ++i) {
        const auto ch = n[i];
#if defined(_WIN32)
        if ((ch >= L'A' && ch <= L'Z' ? ch - L'A' + L'a' : ch) != static_cast<wchar_t>(name[i])) return false;
#else
        if (ch != name[i]) return false;
#endif
    }
    return true;
}

// home, hub, current, selected; then hub, <version> and the program of the launcher's own name, each below the one before and never through a link
int run(int argc, char** argv) {
    const Path self = self_path(), current = parent(self), hubs = parent(current), home = parent(hubs), name = name_of(self);
    if (self.empty() || !named(current, b::kHubCurrent) || !named(hubs, "hub") || home.empty()) {
        c::emit(c::Severity::Error, "launcher", "this launcher starts the current JAGE Hub of a home from <home>/hub/current only, and runs from " + narrow(self) + "; jage-hub-package use <version> places it there");
        return kRefused;
    }
    const std::string where = narrow(hubs);
    const auto refuse = [&](const std::string& why) {
        c::emit(c::Severity::Error, "launcher", "the current JAGE Hub of " + where + " is refused: " + why + "; " + std::string(kSelectOne));
        return kRefused;
    };
    Walk walk;
    if (!walk.open(home, true, true) || !walk.open(hubs, true) || !walk.open(current, true)) {
        if (!walk.open_name.empty()) return refuse(walk.open_name + " may be written by others than its owner (chmod go-w)");
        return refuse(narrow(current) + " is no folder of the home");
    }
    const Path file = joined(current, widen(b::kHubSelection));
    std::string text;
    const Read read = read_selection(walk, file, text);
    if (read == Read::Missing) {
        c::emit(c::Severity::Error, "launcher", "no JAGE Hub is current in " + where + ": " + std::string(kSelectOne));
        return kRefused;
    }
    if (read == Read::Refused) return refuse(narrow(file) + " is no file of one name and at most " + std::to_string(kSelectionLimit) + " bytes that reads without a link");
    const std::string_view version = b::hub_selection_version(text);
    if (version.empty()) return refuse(narrow(file) + " holds no line <version>");
    const Path folder = joined(hubs, widen(version)), program = joined(folder, name);
    if (!walk.open(home, true, true) || !walk.open(hubs, true) || !walk.open(folder, true) || !walk.open(program, false)) {
        if (!walk.open_name.empty()) return refuse(walk.open_name + " may be written by others than its owner (chmod go-w)");
        return refuse(narrow(file) + " names " + std::string(version) + ", no JAGE Hub folder of the home with " + narrow(name) + " reached without a link");
    }
    return start(program, walk, argc, argv);
}


}  // namespace

int main(int argc, char** argv) {
    c::set_diagnostic_sink(&sink, nullptr);
    return run(argc, argv);
}
