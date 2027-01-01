#include "file_server.hpp"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdio>
#include <span>
#include <utility>

#include "jage/build/export_package.hpp"
#include "jage/build/feed.hpp"
#include "jage/core/json.hpp"
#include "jage/core/sha256.hpp"
#include "jage/platform/file.hpp"
#include "jage/platform/time.hpp"
#include "jage/test/test.hpp"

namespace p = jage::platform;
namespace j = jage::core::json;

namespace hubtest {

struct FileServer::Worker {
    jage::test::Thread thread;
};

FileServer::FileServer() = default;

FileServer::~FileServer() {
    stop_ = true;
    worker_.reset();
}

bool FileServer::start() {
    if (!p::net_init() || !listener_.listen("127.0.0.1", 0) || !files_.listen("127.0.0.1", 0)) return false;
    worker_ = std::make_unique<Worker>(Worker{jage::test::Thread([this] { run(); })});
    return true;
}

void FileServer::serve(const std::string& folder) {
    const std::lock_guard<std::mutex> hold(mutex_);
    folder_ = folder;
}
void FileServer::cut_after(std::uint64_t bytes) { cut_ = bytes; }
void FileServer::silence() { silent_ = true; }
void FileServer::answer(int status) { status_ = status; }
void FileServer::pace(int ms) { pace_ = ms; }
void FileServer::heal() {
    silent_ = false;
    status_ = 0;
    pace_ = 0;
    cut_ = 0;
}
std::vector<std::string> FileServer::seen() const {
    const std::lock_guard<std::mutex> hold(mutex_);
    return heads_;
}

void FileServer::run() {
    while (!stop_) {
        p::TcpStream c;
        if (listener_.accept(c, 20) || files_.accept(c, 20)) answer(c);
    }
}

void FileServer::answer(p::TcpStream& c) {
    if (silent_) return;
    std::string head, folder;
    std::uint8_t buf[4096];
    while (head.find("\r\n\r\n") == std::string::npos && c.wait_readable(2000)) {
        const std::ptrdiff_t n = c.recv_some(buf);
        if (n <= 0) break;
        head.append(reinterpret_cast<const char*>(buf), static_cast<std::size_t>(n));
    }
    const std::size_t from_path = head.find(' ') + 1, to_path = head.find(' ', from_path);
    const std::string path = to_path == std::string::npos ? std::string() : head.substr(from_path, to_path - from_path);
    std::transform(head.begin(), head.end(), head.begin(), [](char ch) { return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch - 'A' + 'a') : ch; });
    {
        const std::lock_guard<std::mutex> hold(mutex_);
        heads_.push_back(head);
        folder = folder_;
    }
    // the first host knows releases and sends every file on, the second one holds the files
    const bool first = path.starts_with("/jage/");
    std::string name = first ? path.substr(5) : path;
    for (std::size_t at = name.find("%2B"); at != std::string::npos; at = name.find("%2B", at)) name.replace(at, 3, "+");
    const std::string file = p::join(folder, name.empty() ? name : name.substr(1));
    std::vector<std::uint8_t> body;
    int status = status_;
    if (status == 0) status = !path.empty() && path.find("..") == std::string::npos && p::is_regular_file(file) && p::read_file(file, body) ? 200 : 404;
    if (first && (status == 200 || status == 404)) {
        (void)c.send_all("HTTP/1.1 302 Found\r\nLocation: http://127.0.0.1:" + std::to_string(files_.port()) + path.substr(5) + "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        return;
    }
    if (status != 200) {
        (void)c.send_all("HTTP/1.1 " + std::to_string(status) + " No\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        return;
    }
    std::size_t start = 0;
    if (const std::size_t at = head.find("\r\nrange: bytes="); at != std::string::npos) (void)std::from_chars(head.data() + at + 15, head.data() + head.size(), start);
    std::string extra;
    if (start > 0 && start < body.size()) extra = "Content-Range: bytes " + std::to_string(start) + "-" + std::to_string(body.size() - 1) + "/" + std::to_string(body.size()) + "\r\n";
    else start = 0;
    const std::string tag = jage::core::sha256(body).hex().substr(0, 16);
    if (!c.send_all("HTTP/1.1 " + std::string(start > 0 ? "206 Partial Content" : "200 OK") + "\r\nContent-Length: " + std::to_string(body.size() - start) + "\r\nETag: \"" + tag + "\"\r\n" + extra +
                    "Connection: close\r\n\r\n"))
        return;
    std::size_t end = body.size();
    if (const std::uint64_t cut = cut_; cut > 0 && name.ends_with(".jageexport")) {
        end = std::min<std::size_t>(end, start + static_cast<std::size_t>(cut));
        silent_ = true;
    }
    for (std::size_t at = start; at < end && !stop_;) {
        const std::size_t n = std::min<std::size_t>(pace_ > 0 ? 131072 : end - at, end - at);
        if (!c.send_all(std::span<const std::uint8_t>(body.data() + at, n))) break;
        at += n;
        if (pace_ > 0) p::sleep_ns(std::int64_t{pace_} * 1'000'000);
    }
}

bool add_ballast(const std::string& scratch, const std::string& commit, std::size_t mebibytes) {
    const std::string folder = p::join(scratch, commit + "-root/share");
    std::vector<std::uint8_t> bytes(mebibytes << 20);
    std::uint64_t x = 0x9E3779B97F4A7C15ull;
    for (std::uint8_t& b : bytes) {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        b = static_cast<std::uint8_t>(x >> 32);
    }
    const std::string part = p::join(scratch, commit + "-root/dotnet");
    return p::create_directories(folder) && p::create_directories(part) && p::write_text(p::join(part, "LICENSE.txt"), "a part\n") && p::write_file(p::join(folder, "ballast.bin"), bytes);
}

std::string list_file(const std::string& out, const std::string& repository) { return p::join(out, repository + "/releases/latest/download/engines.json"); }

bool lay_out_hubs(const std::string& feed, const std::string& out) {
    std::string text, signature, error;
    std::vector<p::FileInfo> files;
    const std::string folder = p::join(feed, "hub"), list = p::join(out, "jage-hub/releases/latest/download/hub.json");
    if (!p::read_text(p::join(folder, "hub.json"), text) || !p::read_text(p::join(folder, "hub.sig"), signature) || !p::list_directory(folder, files)) return false;
    j::Object places;
    for (const p::FileInfo& f : files) {
        if (!f.name.ends_with(".jageexport")) continue;
        const std::string place = "jage-hub/releases/download/v1/" + f.name, to = p::join(out, place);
        std::vector<std::uint8_t> bytes;
        if (!p::read_file(p::join(folder, f.name), bytes) || !p::create_directories(std::string(p::parent_path(to))) || !p::write_file(to, bytes)) return false;
        places.emplace_back(f.name, j::Value(place));
    }
    return p::create_directories(std::string(p::parent_path(list))) &&
           p::write_text(list, j::write(j::Value(j::Object{{"format", j::Value("jage-release-list")}, {"version", j::Value(std::int64_t{1})}, {"list", j::Value(text)},
                                                          {"signatures", j::Value(j::Array{j::Value(signature)})}, {"files", j::Value(std::move(places))}})));
}

bool lay_out_source(const std::string& feed, const std::string& out, const std::string& repository) {
    namespace b = jage::build;
    b::FeedView view;
    std::string error, index, signature;
    std::vector<std::string> archives;
    std::vector<b::FeedEntry> added;
    const std::string full_feed = out + "-feed", home = out + "-home";
    if (!p::create_directories(home) || !b::read_feed_view(home, b::FeedSource{"full", feed, {}, {}}, {}, view, error)) return false;
    j::Object places;
    for (const b::FeedIndex& c : view.classes)
        for (const b::FeedEntry& e : c.packages) {
            if (!e.part.empty()) continue;
            const std::string place = "jage-hub/releases/download/engine-" + e.engine_version + "-" + e.engine_commit + "/" + e.file, to = p::join(out, place);
            std::vector<std::uint8_t> bytes;
            archives.push_back(p::join(feed, e.file));
            if (!p::read_file(archives.back(), bytes) || !p::create_directories(std::string(p::parent_path(to))) || !p::write_file(to, bytes)) return false;
            places.emplace_back(e.file, j::Value(place));
        }
    // one write per engine: the list of two engines is newer than the list of one
    for (const std::string& archive : archives)
        if (!b::add_to_feed(full_feed, std::span<const std::string>(&archive, 1), {}, 0, added, error)) {
            std::printf("    add_to_feed: %s\n", error.c_str());
            return false;
        }
    if (!p::read_text(p::join(full_feed, "index.json"), index) || !p::read_text(p::join(full_feed, "index.sig"), signature)) return false;
    const std::string list = list_file(out, repository);
    return p::create_directories(std::string(p::parent_path(list))) &&
           p::write_text(list, j::write(j::Value(j::Object{{"format", j::Value("jage-release-list")}, {"version", j::Value(std::int64_t{1})}, {"list", j::Value(index)},
                                                          {"signatures", j::Value(j::Array{j::Value(signature)})}, {"files", j::Value(std::move(places))}})));
}

}  // namespace hubtest
