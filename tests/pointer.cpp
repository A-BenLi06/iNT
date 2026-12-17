#include "../src/pointer.hpp"
#include <limits>

#define CHECK(expr) do { if (!(expr)) return __LINE__; } while (false)

int main() {
    using namespace iuwp;
    // A portrait frame in a wide client has 150 logical units on each side.
    auto point = mapPointer(400, 200, 300, 600, 175, 100, false);
    CHECK(point && point->x == .25f && point->y == .5f);
    CHECK(!mapPointer(400, 200, 300, 600, 149, 0, false));
    CHECK(!mapPointer(400, 200, 300, 600, 250, 100, false));
    CHECK(!mapPointer(200, 400, 600, 300, 100, 149, false));
    CHECK(!mapPointer(200, 400, 600, 300, 100, 250, false));
    CHECK(mapPointer(233, 600, 1170, 2532, 0, 300, false));
    CHECK(!mapPointer(233, 600, 1170, 2532, 233, 300, false));
    auto origin = mapPointer(200, 400, 600, 300, 0, 150, false);
    CHECK(origin && origin->x == 0 && origin->y == 0);
    auto edge = mapPointer(400, 200, 300, 600, -12, 250, true);
    CHECK(edge && edge->x == 0 && edge->y == 1);
    CHECK(!mapPointer(0, 100, 100, 100, 1, 2, true));
    CHECK(!mapPointer(200, 100, 100, 0, 1, 2, true));
    CHECK(!mapPointer(200, 100, 100, 100, 0, std::numeric_limits<double>::quiet_NaN(), true));

    PointerQueue q;
    CHECK(!q.poll() && !q.contact());
    CHECK(!q.push(IUWP_POINTER_MOVE, 1, *point));
    CHECK(q.push(IUWP_POINTER_DOWN, 1, *origin));
    CHECK(!q.push(IUWP_POINTER_DOWN, 2, *origin));
    CHECK(!q.push(IUWP_POINTER_CANCEL, 2) && q.contact() == 1);
    for (unsigned i = 0; i < 1000; ++i) CHECK(q.push(IUWP_POINTER_MOVE, 1, *origin));
    CHECK(q.push(IUWP_POINTER_MOVE, 1, *point));
    CHECK(q.push(IUWP_POINTER_UP, 1, *edge));
    CHECK(!q.contact() && !q.push(IUWP_POINTER_CANCEL, 1));
    auto down = q.poll(), move = q.poll(), up = q.poll();
    CHECK(down && down->phase == IUWP_POINTER_DOWN && down->id == 1);
    CHECK(move && move->phase == IUWP_POINTER_MOVE && move->x == point->x && move->y == point->y);
    CHECK(up && up->phase == IUWP_POINTER_UP && up->x == 0 && up->y == 1);
    CHECK(down->time_ns <= move->time_ns && move->time_ns <= up->time_ns && !q.poll());

    // Fill the queue with complete taps. Free just enough space for another
    // press and its cancellation, then move before the consumer catches up.
    unsigned taps = 0;
    while (q.push(IUWP_POINTER_DOWN, taps, *origin)) {
        CHECK(q.push(IUWP_POINTER_UP, taps, *origin));
        CHECK(++taps < 1024);
    }
    CHECK(taps && !q.contact());
    CHECK(q.poll() && q.poll());
    CHECK(q.push(IUWP_POINTER_DOWN, taps, *origin));
    CHECK(q.push(IUWP_POINTER_MOVE, taps, *point));
    CHECK(q.push(IUWP_POINTER_CANCEL, taps));
    CHECK(!q.push(IUWP_POINTER_UP, taps, *edge));
    for (unsigned id = 1; id < taps; ++id) {
        down = q.poll();
        up = q.poll();
        CHECK(down && down->phase == IUWP_POINTER_DOWN && down->id == id);
        CHECK(up && up->phase == IUWP_POINTER_UP && up->id == id);
    }
    down = q.poll();
    auto cancel = q.poll();
    CHECK(down && down->phase == IUWP_POINTER_DOWN && down->id == taps);
    CHECK(cancel && cancel->phase == IUWP_POINTER_CANCEL && cancel->id == taps);
    CHECK(cancel->x == point->x && cancel->y == point->y && !q.poll());
    return 0;
}
