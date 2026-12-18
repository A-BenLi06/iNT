#include "../src/pointer.hpp"
#include <limits>
#include <string>

#define CHECK(expr) do { if (!(expr)) return __LINE__; } while (false)

static bool matches(const std::optional<IuwpInput>& event, uint32_t key, std::u16string_view text = {}) {
    if (!event || event->key != key || event->length != text.size()) return false;
    const auto& p = event->pointer;
    if (key && (p.phase || p.id || p.x || p.y || p.time_ns)) return false;
    return std::equal(text.begin(), text.end(), event->text) &&
        std::all_of(event->text + text.size(), std::end(event->text), [](uint16_t c) { return !c; });
}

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
    CHECK(!q.wheel(*point, 0) && !q.wheel(*point, std::numeric_limits<float>::infinity()));
    WheelBatch batch{};
    CHECK(q.wheel(*point, .125f, &batch));
    auto sequence = batch.sequence;
    CHECK(sequence && batch.delta == .125f);
    CHECK(q.wheel(*point, .25f, &batch) && batch.sequence == sequence && batch.delta == .375f);
    CHECK(q.pushKey(IUWP_KEY_DELETE));
    CHECK(q.wheel(*point, -2, &batch) && batch.sequence == sequence + 1 && batch.delta == -1);
    CHECK(q.wheel(*origin, 2, &batch) && batch.sequence == sequence + 2 && batch.delta == 1);
    auto wheel = q.pollInput();
    CHECK(wheel && wheel->key == IUWP_KEY_WHEEL && !wheel->pointer.phase && !wheel->length);
    CHECK(wheel->pointer.x == point->x && wheel->pointer.y == point->y && wheel->wheel == .375f);
    CHECK(matches(q.pollInput(), IUWP_KEY_DELETE));
    CHECK(q.pollInput()->wheel == -1 && q.pollInput()->wheel == 1 && q.empty());
    CHECK(q.wheel(*point, .25f, &batch) && batch.sequence == sequence + 3);
    CHECK(q.wheel(*point, -.25f, &batch) && batch.sequence == sequence + 3 && batch.delta == 0);
    CHECK(q.pollInput()->wheel == 0 && q.empty());
    CHECK(!q.push(IUWP_POINTER_MOVE, 1, *point));
    CHECK(q.push(IUWP_POINTER_DOWN, 1, *origin));
    CHECK(!q.wheel(*point, .25f));
    CHECK(!q.push(IUWP_POINTER_DOWN, 2, *origin));
    CHECK(!q.push(IUWP_POINTER_CANCEL, 2) && q.contact() == 1);
    for (unsigned i = 1; i <= 1000; ++i)
        CHECK(q.push(IUWP_POINTER_MOVE, 1, {i / 1000.f, .5f}));
    CHECK(q.push(IUWP_POINTER_UP, 1, *edge));
    CHECK(!q.contact() && !q.push(IUWP_POINTER_CANCEL, 1));
    auto down = q.poll();
    CHECK(down && down->phase == IUWP_POINTER_DOWN && down->id == 1);
    auto previous = down->time_ns;
    for (unsigned i : {1, 2, 999, 1000}) {
        auto move = q.poll();
        CHECK(move && move->phase == IUWP_POINTER_MOVE && move->id == 1);
        CHECK(move->x == i / 1000.f && move->y == .5f && move->time_ns > previous);
        previous = move->time_ns;
    }
    auto up = q.poll();
    CHECK(up && up->phase == IUWP_POINTER_UP && up->x == 0 && up->y == 1);
    CHECK(previous < up->time_ns && !q.poll());

    // Scripted gestures use the same history and never interleave with
    // an existing contact. Check timestamps even with no rendering delay.
    CHECK(q.swipe({0, 1}, {1, 0}) && !q.swipe(*origin, *point));
    down = q.poll();
    CHECK(down && down->time_ns > up->time_ns && down->phase == IUWP_POINTER_DOWN);
    previous = down->time_ns;
    float x = 0;
    for (int i = 0; i < 4; ++i) {
        auto move = q.poll();
        CHECK(move && move->phase == IUWP_POINTER_MOVE && move->id == down->id);
        CHECK(move->x > x && move->x < 1 && move->y == 1 - move->x && move->time_ns > previous);
        previous = move->time_ns;
        x = move->x;
    }
    up = q.poll();
    CHECK(up && up->phase == IUWP_POINTER_UP && up->x == 1 && up->y == 0);
    CHECK(up->time_ns - down->time_ns == 350000000 && previous < up->time_ns && !q.poll());
    CHECK(q.push(IUWP_POINTER_DOWN, 2, *point) && q.poll()->time_ns > up->time_ns);
    CHECK(!q.swipe(*origin, *point));
    CHECK(q.push(IUWP_POINTER_CANCEL, 2) && q.poll()->phase == IUWP_POINTER_CANCEL);

    // Fill the queue with complete taps. Free just enough space for another
    // press and its cancellation, then move before the consumer catches up.
    unsigned taps = 0;
    while (q.push(IUWP_POINTER_DOWN, taps, *origin)) {
        CHECK(q.push(IUWP_POINTER_UP, taps, *origin));
        CHECK(++taps < 1024);
    }
    CHECK(taps && !q.contact() && !q.wheel(*point, .25f));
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

    // Adjacent input of one type may coalesce, never across a different type.
    CHECK(q.pushKey(IUWP_KEY_TEXT, u"中文"));
    CHECK(q.pushKey(IUWP_KEY_TEXT, u"\U0001f600"));
    CHECK(q.push(IUWP_POINTER_DOWN, 7, *origin));
    CHECK(q.push(IUWP_POINTER_MOVE, 7, *point));
    CHECK(q.pushKey(IUWP_KEY_DELETE));
    CHECK(q.push(IUWP_POINTER_MOVE, 7, *edge));
    CHECK(q.pushKey(IUWP_KEY_RETURN));
    CHECK(q.push(IUWP_POINTER_UP, 7, *edge));
    CHECK(q.pushKey(IUWP_KEY_ESCAPE));
    CHECK(matches(q.pollInput(), IUWP_KEY_TEXT, u"中文\U0001f600"));
    auto event = q.pollInput();
    CHECK(matches(event, 0) && event->pointer.phase == IUWP_POINTER_DOWN);
    event = q.pollInput();
    CHECK(matches(event, 0) && event->pointer.phase == IUWP_POINTER_MOVE && event->pointer.x == point->x);
    CHECK(matches(q.pollInput(), IUWP_KEY_DELETE));
    event = q.pollInput();
    CHECK(matches(event, 0) && event->pointer.phase == IUWP_POINTER_MOVE && event->pointer.x == edge->x);
    CHECK(matches(q.pollInput(), IUWP_KEY_RETURN));
    event = q.pollInput();
    CHECK(matches(event, 0) && event->pointer.phase == IUWP_POINTER_UP);
    CHECK(matches(q.pollInput(), IUWP_KEY_ESCAPE) && !q.pollInput());

    constexpr size_t limit = std::size(IuwpInput{}.text);
    std::u16string prefix(limit - 1, u'a'), block(limit, u'b');
    CHECK(q.pushKey(IUWP_KEY_TEXT, prefix));
    CHECK(!q.pushKey(0) && !q.pushKey(IUWP_KEY_TEXT) && !q.pushKey(IUWP_KEY_RETURN, u"x"));
    CHECK(!q.pushKey(IUWP_KEY_TEXT, u"x\xd800") && !q.pushKey(IUWP_KEY_TEXT, u"\xdc00"));
    CHECK(q.pushKey(IUWP_KEY_TEXT, u"\U0001f642" + block));
    CHECK(matches(q.pollInput(), IUWP_KEY_TEXT, prefix));
    CHECK(matches(q.pollInput(), IUWP_KEY_TEXT, u"\U0001f642" + block.substr(2)));
    CHECK(matches(q.pollInput(), IUWP_KEY_TEXT, u"bb") && !q.pollInput());

    // A failed multi-event insert cannot write a partial prefix or steal UP.
    CHECK(q.push(IUWP_POINTER_DOWN, 8, *origin));
    CHECK(q.pushKey(IUWP_KEY_TEXT, u"1"));
    CHECK(!q.pushKey(IUWP_KEY_TEXT, std::u16string(limit * taps * 2, u'z')));
    for (unsigned i = 0; i < taps * 2 - 3; ++i) CHECK(q.pushKey(IUWP_KEY_TEXT, block));
    CHECK(q.pushKey(IUWP_KEY_TEXT, prefix));
    CHECK(!q.pushKey(IUWP_KEY_DELETE) && !q.pushKey(IUWP_KEY_TEXT, u"z"));
    CHECK(q.push(IUWP_POINTER_UP, 8, *point));
    CHECK(!q.pushKey(IUWP_KEY_RETURN));
    down = q.poll();
    CHECK(down && down->phase == IUWP_POINTER_DOWN);
    CHECK(matches(q.pollInput(), IUWP_KEY_TEXT, u"1" + block.substr(1)));
    // Legacy polling discards keyboard events and still delivers the release.
    up = q.poll();
    CHECK(up && up->phase == IUWP_POINTER_UP && up->id == 8);
    CHECK(!q.pollInput() && !q.contact());
    CHECK(q.pushKey(IUWP_KEY_ESCAPE) && q.pushKey(IUWP_KEY_TEXT, u"x"));
    CHECK(matches(q.pollInput(), IUWP_KEY_ESCAPE));
    CHECK(matches(q.pollInput(), IUWP_KEY_TEXT, u"x"));
    CHECK(q.pushKey(IUWP_KEY_DELETE) && !q.poll() && !q.pollInput());
    return 0;
}
