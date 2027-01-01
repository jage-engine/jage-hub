#pragma once
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "jage/platform/net.hpp"

namespace hubtest {

// A folder of fixed files served on this machine as GitHub serves release files: an address sends on to a second host, which answers 200 or one range
// with a strong ETag. An address the folder does not hold is sent on once and then answered 404.
class FileServer {
public:
    FileServer();
    ~FileServer();
    FileServer(const FileServer&) = delete;
    FileServer& operator=(const FileServer&) = delete;
    [[nodiscard]] bool start();
    [[nodiscard]] std::string address() const { return "http://127.0.0.1:" + std::to_string(listener_.port()) + "/jage"; }
    void serve(const std::string& folder);
    // The next package answer ends after `bytes`; every connection after it closes unanswered until heal().
    void cut_after(std::uint64_t bytes);
    void silence();             // every connection closes unanswered
    void answer(int status);    // this status for everything
    void pace(int ms);          // 128 KiB per `ms`
    void heal();
    [[nodiscard]] std::vector<std::string> seen() const;  // the request heads, lower case
private:
    void run();
    void answer(jage::platform::TcpStream& c);
    jage::platform::TcpListener listener_, files_;
    struct Worker;
    std::unique_ptr<Worker> worker_;
    std::atomic<bool> stop_{false}, silent_{false};
    std::atomic<int> status_{0}, pace_{0};
    std::atomic<std::uint64_t> cut_{0};
    mutable std::mutex mutex_;
    std::string folder_;
    std::vector<std::string> heads_;
};

// Files for the engine `commit` before pack_standin packs it: a part of its own, so a core is packed beside the full package, and bytes that do
// not compress, so its download has pieces to show and to break.
[[nodiscard]] bool add_ballast(const std::string& scratch, const std::string& commit, std::size_t mebibytes);

// The engines of a folder feed as the public source holds them below `out`: the signed list in the newest release of `repository`, each engine's full
// package in a release of its own.
[[nodiscard]] bool lay_out_source(const std::string& feed, const std::string& out, const std::string& repository = "jage-hub");
// The Hubs of a folder feed's listing as the public source holds them: the signed list in the newest release, each archive in its version's.
[[nodiscard]] bool lay_out_hubs(const std::string& feed, const std::string& out);
// The list file of `repository` below `out`.
[[nodiscard]] std::string list_file(const std::string& out, const std::string& repository = "jage-hub");

}  // namespace hubtest
