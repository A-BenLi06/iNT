#pragma once
#include <cstdint>
#include <functional>
#include <span>
#include <vector>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>

namespace iuwp::trust {
using Interrupted = std::function<bool()>;
using Client = std::function<std::vector<uint8_t>(std::span<const uint8_t>, uint32_t, const Interrupted&)>;
// One serial channel per app process. The requester always waits for its
// own answer. A timed-out exchange closes this channel permanently.
class Channel {
    enum class State { idle, submitted, processing, answered };
    State state = State::idle;
    std::mutex mutex;
    std::condition_variable changed;
    std::atomic_bool stopped{false};
    std::vector<uint8_t> response;

public:
    std::vector<uint8_t> request;
    uint32_t client = 0;
    bool closed() const { return stopped.load(); }
    void close() {
        std::lock_guard lock(mutex);
        stopped = true;
        changed.notify_all();
    }
    std::vector<uint8_t> send(std::span<const uint8_t> body, uint32_t pid, const Interrupted& interrupted) {
        using namespace std::chrono;
        std::unique_lock lock(mutex);
        if (closed() || !pid || body.empty() || state != State::idle || (client && client != pid)) return {};
        if (!client) client = pid;
        request.assign(body.begin(), body.end());
        state = State::submitted;
        changed.notify_one();
        auto until = steady_clock::now() + seconds(30);
        while (!closed() && state != State::answered) {
            if (steady_clock::now() >= until || (interrupted && interrupted())) {
                stopped = true;
                changed.notify_all();
                break;
            }
            changed.wait_for(lock, milliseconds(25));
        }
        if (closed()) return {};
        state = State::idle;
        return std::move(response);
    }
    // The helper parks after replying, keeping the daemon and its private
    // cache alive. It can resume only with another request from this app.
    bool receive(std::vector<uint8_t> reply = {}) {
        std::unique_lock lock(mutex);
        if (!reply.empty()) {
            if (state != State::processing || closed()) return false;
            response = std::move(reply);
            state = State::answered;
            changed.notify_one();
        }
        changed.wait(lock, [&] {return closed() || state == State::submitted;});
        if (closed()) return false;
        state = State::processing;
        return true;
    }
};
}
