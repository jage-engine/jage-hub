#pragma once
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include "jage/platform/window.hpp"

namespace jage::hub {

// Work off the window's thread: an engine query blocks up to its limit, so the window hands it here and applies its result in a frame.
class Background {
public:
    Background() = default;
    Background(const Background&) = delete;
    Background& operator=(const Background&) = delete;
    ~Background() {
        for (Task& t : tasks_)
            if (t.thread.joinable()) t.thread.join();
    }

    // `work` runs on a thread of its own; `done` runs on the window's thread in the next poll after it ended.
    void run(std::function<void()> work, std::function<void()> done) {
        auto finished = std::make_shared<Finished>();
        Task t;
        t.finished = finished;
        t.done = std::move(done);
        t.thread = std::thread([finished, work = std::move(work)] {
            work();
            {
                const std::lock_guard<std::mutex> hold(finished->mutex);
                finished->value = true;
            }
            platform::wake_events();
        });
        tasks_.push_back(std::move(t));
    }

    // The `done` of every task that ended, in the order they were started; true when one ran.
    bool poll() {
        bool ran = false;
        for (std::size_t i = 0; i < tasks_.size();) {
            bool ended = false;
            {
                const std::lock_guard<std::mutex> hold(tasks_[i].finished->mutex);
                ended = tasks_[i].finished->value;
            }
            if (!ended) { ++i; continue; }
            tasks_[i].thread.join();
            std::function<void()> done = std::move(tasks_[i].done);
            tasks_.erase(tasks_.begin() + static_cast<std::ptrdiff_t>(i));
            if (done) done();
            ran = true;
        }
        return ran;
    }

    [[nodiscard]] bool busy() const noexcept { return !tasks_.empty(); }

private:
    struct Finished {
        std::mutex mutex;
        bool value = false;
    };
    struct Task {
        std::shared_ptr<Finished> finished;
        std::function<void()> done;
        std::thread thread;
    };
    std::vector<Task> tasks_;
};

}  // namespace jage::hub
