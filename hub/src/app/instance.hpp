#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "jage/platform/file.hpp"

namespace jage::hub {

// One window per user: it holds <state>/instance.lock and reads what other starts leave in <state>/requests/.
struct OpenRequest {
    std::string page;             // empty: the window stays on its page
    std::int64_t written_ns = 0;  // the wall time in the file's name
    std::string project;          // a project folder the window selects; empty: none
    std::string engine;           // the engine commit the engine pages show; empty: theirs
    bool uninstall = false;       // About with Uninstall asked (the Windows uninstall entry)
    bool add_feed = false;        // Engines with "Add a feed"
};

inline constexpr std::uint64_t kMaxRequestBytes = 64 * 1024;
inline constexpr std::int64_t kFreshRequestNs = 5'000'000'000;
inline constexpr std::int64_t kForwardWaitNs = 3'000'000'000;
inline constexpr std::int64_t kPartLifeNs = 10'000'000'000;

[[nodiscard]] std::string instance_lock_path(std::string_view state);
[[nodiscard]] std::string requests_directory(std::string_view state);

// The state folder and its requests folder, each readable by its owner only.
[[nodiscard]] bool make_state_directory(std::string_view state, std::string& error);

// Writes the request owner-only as <wall ns>-<pid>.json through a .part file; `file` is the request's path.
[[nodiscard]] bool write_request(std::string_view state, const OpenRequest& request, std::string& file, std::string& error);
// The waiting requests oldest first, each removed as it is read; any other entry is removed with a warning.
[[nodiscard]] std::vector<OpenRequest> take_requests(std::string_view state);
// A window's start: removes every waiting request and returns the newest written within kFreshRequestNs of `now_ns`.
[[nodiscard]] bool take_start_request(std::string_view state, std::int64_t now_ns, OpenRequest& out);

// What became of a request left for the window that holds the lock.
enum class Forwarded : unsigned char {
    Taken,     // the window read it
    Waiting,   // the window holds the lock and has not read it yet
    TakeOver,  // the window ended: `lock` is now held and the request removed
    Failed
};
[[nodiscard]] Forwarded forward_request(std::string_view state, const OpenRequest& request, platform::FileLock& lock, std::int64_t wait_ns,
                                        std::string& error);

}  // namespace jage::hub
