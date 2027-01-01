// hub.requests: the request folder of the single instance, its privacy, what it refuses, the start rule and the forwarding.
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "app/instance.hpp"
#include "jage/platform/file.hpp"
#include "jage/platform/time.hpp"
#include "jage/test/test.hpp"
#include "jage/test/timing.hpp"
#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace p = jage::platform;
using jage::hub::OpenRequest;

namespace {

std::span<const std::uint8_t> bytes_of(const std::string& text) { return {reinterpret_cast<const std::uint8_t*>(text.data()), text.size()}; }

std::string request_text(const std::string& page) { return "{\"format\": \"jage-hub-request\", \"version\": 1, \"command\": \"open\", \"page\": \"" + page + "\"}"; }

std::string request_name(std::int64_t stamp, const char* suffix) {
    char name[64];
    std::snprintf(name, sizeof name, "%020lld-7%s", static_cast<long long>(stamp), suffix);
    return name;
}

std::size_t entries(const std::string& dir) {
    std::vector<p::FileInfo> list;
    return p::list_directory(dir, list) ? list.size() : 0;
}

}  // namespace

JAGE_TEST(requests, the_folders_and_each_request_are_their_owners_only_and_read_back_in_order) {
    const jage::test::TempDir tmp("hub-requests-private");
    const std::string state = tmp.child("state");
    std::string first, second, error;
    JAGE_CHECK(jage::hub::write_request(state, OpenRequest{"engines", 0, {}, {}}, first, error) && jage::hub::write_request(state, OpenRequest{"", 0, "/games/Glimmer", "0ff3a47041d9"}, second, error));
    JAGE_CHECK(p::is_owner_only(state) && p::is_owner_only(jage::hub::requests_directory(state)) && p::is_owner_only(first) && p::is_owner_only(second));
    const std::vector<OpenRequest> got = jage::hub::take_requests(state);
    JAGE_CHECK(got.size() == 2 && got[0].page == "engines" && got[1].page.empty() && got[0].project.empty() && got[1].project == "/games/Glimmer" && got[1].engine == "0ff3a47041d9" && got[0].engine.empty() && got[0].written_ns <= got[1].written_ns && got[0].written_ns > 0);
    JAGE_CHECK(entries(jage::hub::requests_directory(state)) == 0);
}

JAGE_TEST(requests, a_reader_removes_what_is_no_request_without_following_or_blocking_on_it) {
    const jage::test::TempDir tmp("hub-requests-refused");
    const std::string state = tmp.child("state");
    std::string error;
    JAGE_CHECK(jage::hub::make_state_directory(state, error));
    const std::string dir = jage::hub::requests_directory(state);
    const std::int64_t now = p::wall_ns();
    // over the size bound, another name, a stale writer's file, a fresh writer's file that is still being written
    JAGE_CHECK(p::create_private(p::join(dir, request_name(now, ".json")), bytes_of(request_text(std::string(jage::hub::kMaxRequestBytes, 'a')))));
    JAGE_CHECK(p::create_private(p::join(dir, "notes.txt"), bytes_of("x")));
    JAGE_CHECK(p::create_private(p::join(dir, request_name(now - 1, ".part")), bytes_of("{")));
    JAGE_CHECK(p::set_modified_time(p::join(dir, request_name(now - 1, ".part")), now - 2 * jage::hub::kPartLifeNs));
    JAGE_CHECK(p::create_private(p::join(dir, request_name(now + 1, ".part")), bytes_of("{")));
#if !defined(_WIN32)
    // readable by others, a link to a request outside, a FIFO under a request's name
    const std::string open_file = p::join(dir, request_name(now + 2, ".json"));
    JAGE_CHECK(p::write_text(open_file, request_text("learn")) && ::chmod(open_file.c_str(), 0644) == 0);
    const std::string outside = tmp.child("outside.json");
    JAGE_CHECK(p::create_private(outside, bytes_of(request_text("about"))));
    JAGE_CHECK(::symlink(outside.c_str(), p::join(dir, request_name(now + 3, ".json")).c_str()) == 0);
    JAGE_CHECK(::mkfifo(p::join(dir, request_name(now + 4, ".json")).c_str(), 0600) == 0);
#endif
    const std::int64_t start = p::monotonic_ns();
    const std::vector<OpenRequest> got = jage::hub::take_requests(state);
    JAGE_CHECK(got.empty());
    JAGE_CHECK(jage::test::hang_guard("reading a folder with a FIFO in it", static_cast<double>(p::monotonic_ns() - start) / 1e9, 10.0, "s"));
    // only the writer's fresh file stays, and a link's target is untouched
    std::vector<p::FileInfo> left;
    JAGE_CHECK(p::list_directory(dir, left) && left.size() == 1 && left.front().name == request_name(now + 1, ".part"));
#if !defined(_WIN32)
    JAGE_CHECK(p::exists(outside));
#endif
}

JAGE_TEST(requests, a_window_start_drops_old_requests_and_takes_the_newest_fresh_one) {
    const jage::test::TempDir tmp("hub-requests-start");
    const std::string state = tmp.child("state");
    std::string error;
    JAGE_CHECK(jage::hub::make_state_directory(state, error));
    const std::string dir = jage::hub::requests_directory(state);
    const std::int64_t now = p::wall_ns();
    JAGE_CHECK(p::create_private(p::join(dir, request_name(now - 60'000'000'000, ".json")), bytes_of(request_text("learn"))));
    JAGE_CHECK(p::create_private(p::join(dir, request_name(now - 2'000'000'000, ".json")), bytes_of(request_text("engines"))));
    JAGE_CHECK(p::create_private(p::join(dir, request_name(now - 1'000'000'000, ".json")), bytes_of(request_text("about"))));
    OpenRequest fresh;
    JAGE_CHECK(jage::hub::take_start_request(state, now, fresh) && fresh.page == "about" && entries(dir) == 0);
    // a request only a crashed window left is no start request
    JAGE_CHECK(p::create_private(p::join(dir, request_name(now - 60'000'000'000, ".json")), bytes_of(request_text("learn"))));
    JAGE_CHECK(!jage::hub::take_start_request(state, now, fresh) && entries(dir) == 0);
}

JAGE_TEST(requests, a_forwarded_request_is_taken_waits_or_hands_the_window_over_when_the_window_ends) {
    const jage::test::TempDir tmp("hub-requests-forward");
    const std::string state = tmp.child("state");
    std::string error;
    p::FileLock window;
    if (!jage::hub::make_state_directory(state, error) || !window.acquire(jage::hub::instance_lock_path(state))) { JAGE_CHECK(false); return; }
    // the window reads it
    std::vector<OpenRequest> served;
    std::thread reader([&] {
        for (int i = 0; i < 300 && served.empty(); ++i) {
            served = jage::hub::take_requests(state);
            p::sleep_ns(10'000'000);
        }
    });
    p::FileLock mine;
    const jage::hub::Forwarded taken = jage::hub::forward_request(state, OpenRequest{"engines", 0, {}, {}}, mine, jage::hub::kForwardWaitNs, error);
    reader.join();
    JAGE_CHECK(taken == jage::hub::Forwarded::Taken && served.size() == 1 && served.front().page == "engines");
    // the window does not read it in time: the request stays for it
    JAGE_CHECK(jage::hub::forward_request(state, OpenRequest{"learn", 0, {}, {}}, mine, 200'000'000, error) == jage::hub::Forwarded::Waiting);
    JAGE_CHECK(entries(jage::hub::requests_directory(state)) == 1);
    (void)jage::hub::take_requests(state);
    // the window ends while the request waits: this start holds the lock and its request is gone
    std::thread quit([&] {
        p::sleep_ns(200'000'000);
        window.release();
    });
    const jage::hub::Forwarded over = jage::hub::forward_request(state, OpenRequest{"about", 0, {}, {}}, mine, jage::hub::kForwardWaitNs, error);
    quit.join();
    JAGE_CHECK(over == jage::hub::Forwarded::TakeOver && entries(jage::hub::requests_directory(state)) == 0);
    p::FileLock third;
    bool busy = false;
    JAGE_CHECK(!third.acquire(jage::hub::instance_lock_path(state), &busy) && busy);
}
