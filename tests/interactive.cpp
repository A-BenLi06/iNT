#include "../src/interactive.hpp"

#define CHECK(condition) do { if (!(condition)) return __LINE__; } while (false)

int main() {
    using namespace std::chrono;
    using Time = steady_clock::time_point;
    iuwp::InteractiveBudget budget;
    budget.configure(1s, 1'000'000);
    auto deadline = Time{} + 1s;
    uint64_t left = 1'000;
    budget.polled(true);
    budget.idle(Time{}, Time{} + 500ms, deadline, left);
    CHECK(deadline == Time{} + 1s && left == 1'000); // no first frame
    budget.submitted();
    budget.polled(false);
    budget.idle(Time{}, Time{} + 500ms, deadline, left);
    CHECK(deadline == Time{} + 1s && left == 1'000); // received input
    budget.polled(true);
    budget.idle(Time{} + 990ms, Time{} + 991ms, deadline, left);
    CHECK(deadline == Time{} + 1002ms && left == 2'000);
    budget.idle(Time{} + 991ms, Time{} + 999ms, deadline, left);
    CHECK(deadline == Time{} + 1002ms && left == 2'000); // no double credit
    budget.polled(true);
    budget.idle(Time{} + 999ms, Time{} + 3s, deadline, left);
    CHECK(deadline == Time{} + 4s && left == 1'000'000);
    auto now = Time{} + 3s;
    for (int i = 0; i < 100; ++i) {
        now += 33ms;
        left -= 10'000;
        budget.polled(true);
        budget.idle(now - 30ms, now, deadline, left);
        CHECK(deadline == now + 1s && left == 1'000'000);
    }
    // Repeated tiny waits cannot keep a busy application alive.
    for (int i = 0; i < 11; ++i) {
        now += 101ms;
        budget.polled(true);
        budget.idle(now - 1ms, now, deadline, left);
    }
    CHECK(now >= deadline);
}
