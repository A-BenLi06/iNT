// Per-application mailbox between the app and its private trustd CPU.
#pragma once
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace iuwp::trust {
class Channel {
    using Bytes = std::vector<uint8_t>;
    using Clock = std::chrono::steady_clock;
    struct Job {
        uint64_t ticket;
        Clock::time_point deadline;
        Bytes bytes;
    };
    // In order: completed replies, at most one job executing on trustd,
    // then requests still waiting for it. No Mach names cross this boundary.
    std::deque<Job> jobs;
    size_t completed = 0;
    uint64_t next = 1;
    bool processing = false;
    std::mutex mutex;
    std::condition_variable changed;
    std::atomic_bool stopped{false};

    void stop() {
        if (!stopped.exchange(true) && onStop) onStop();
        changed.notify_all();
    }

public:
    static constexpr size_t limit = 16;
    static constexpr size_t maxBytes = 65536 - 24; // Mach message minus header
    // Installed before submission. A timeout must also release a relay blocked in ReadFile.
    std::function<void()> onStop;
    // In the dedicated worker only, exchange one bounded body at a time
    // with the owning application's mailbox. No guest port names cross.
    std::function<bool(const Bytes&, Bytes&)> exchange;
    // Only the daemon reads these after its first successful receive.
    Bytes request;
    uint32_t client = 0;
    bool shared = false;
    bool closed() const { return stopped.load(); }
    void close() {
        std::lock_guard lock(mutex);
        stop();
    }

    uint64_t submit(std::span<const uint8_t> body, uint32_t pid, Clock::time_point deadline) {
        std::lock_guard lock(mutex);
        if (closed() || !pid || body.empty() || body.size() > maxBytes || jobs.size() >= limit ||
            (client && client != pid) || !next) return 0;
        if (!client) client = pid;
        jobs.push_back({next++, deadline, Bytes(body.begin(), body.end())});
        changed.notify_all();
        return jobs.back().ticket;
    }

    // nullopt means still pending. An empty reply is a permanent failure.
    // Discard late replies instead of associating them with a later request.
    std::optional<Bytes> take(uint64_t ticket) {
        std::lock_guard lock(mutex);
        // receive() accepted the completed prefix before its deadlines.
        // A later shutdown must not revoke those replies while the client
        // scheduler is still waiting to run. Never expose unfinished jobs.
        if (closed() && !completed) return Bytes{};
        if (jobs.empty() || ticket != jobs.front().ticket ||
            (!completed && Clock::now() >= jobs.front().deadline)) {
            completed = 0; // A ticket mismatch invalidates the whole stream.
            stop();
            return Bytes{};
        }
        if (!completed) return std::nullopt;
        auto result = std::move(jobs.front().bytes);
        jobs.pop_front();
        --completed;
        return result;
    }

    // Only called by the host scheduler when no guest thread is runnable.
    void waitUntil(Clock::time_point when) {
        std::unique_lock lock(mutex);
        changed.wait_until(lock, when, [&] { return closed() || completed; });
    }

    // The daemon sends its previous reply and receives the next job under
    // the same lock. It never accesses application ports or guest memory.
    bool receive(Bytes reply = {}) {
        std::unique_lock lock(mutex);
        if (closed()) return false;
        if (exchange) {
            if (exchange(reply, request)) return true;
            stop();
            return false;
        }
        if (processing != !reply.empty() || reply.size() > maxBytes) {
            stop();
            return false;
        }
        if (processing) {
            auto& job = jobs[completed];
            if (Clock::now() >= job.deadline) {
                stop();
                return false;
            }
            job.bytes = std::move(reply);
            ++completed;
            processing = false;
            changed.notify_all();
        }
        changed.wait(lock, [&] { return closed() || completed < jobs.size(); });
        if (closed()) return false;
        auto& job = jobs[completed];
        if (Clock::now() >= job.deadline) {
            stop();
            return false;
        }
        request = std::move(job.bytes);
        processing = true;
        return true;
    }
};
using Client = std::function<Channel&()>;
}
